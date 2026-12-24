#include <string.h>
#include <stdio.h>
#include <unity.h>
#include "../../../../lib/ConfigStore/ConfigValidate.h"
#include "../../../../lib/ConfigStore/ConfigScan.h"
void setUp(void) {} void tearDown(void) {}

/* CRC 向量期望值由 Python zlib 独立生成（附录 E/十轮约束） */

/* ---- 批2：60 槽最坏体（互审 C-P1-5：48B 全反斜杠名 cfgOutJsonStr 转义翻倍；
 * 断言最坏体 < 写门 8184 且 > 旧门 4096（证扩门必要性）+ 超门拒绝路径） ---- */
void test_band_json_worstcase_60(void)
{
    static RadioPresetSlot slots[CFG_SLOTS];
    memset(slots, 0, sizeof(slots));
    for (int i = 0; i < CFG_SLOTS; i++)
    {
        slots[i].freqKhz = 108000;
        memset(slots[i].name, '\\', 48); /* 48 字节全反斜杠=转义最坏名 */
        slots[i].name[48] = 0;
    }
    char buf[CFG_BAND_JSON_CAP];
    size_t crcOff = 0;
    long n = cfgBuildBandJson(buf, CFG_BAND_JSON_CAP, 7, slots, CFG_SLOTS, &crcOff);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_TRUE(n <= CFG_BAND_JSON_CAP - 8);  /* 写门内（buildBandCb2 同判据） */
    TEST_ASSERT_TRUE((size_t)n > 4096);            /* 超旧 4K 门=扩门必要性实证 */
    /* crc 占位偏移=头长（变长按 rev 位数）：buf[crcOff..] 应为 10 位零占位 */
    TEST_ASSERT_EQUAL_INT(0, memcmp(buf + crcOff, "0000000000", 10));
    /* 旧门口径（附录 K 时代 2048/4096）必拒——回归保护 */
    long n4096 = cfgBuildBandJson(buf, 4096, 7, slots, CFG_SLOTS, &crcOff);
    TEST_ASSERT_EQUAL_INT(-1, n4096);
}

/* 2.26.49 频率别名：120 条 × 48B 名必须落在 12KB 写门内、且超旧 8KB 门
 * （证明独立 CFG_ALIAS_JSON_CAP 必要）；超 12KB 必须拒绝。 */
void test_alias_json_capacity_120(void)
{
    static char names[CFG_ALIAS_MAX][CFG_NAME_MAX + 1];
    ConfigFmEntry e[CFG_ALIAS_MAX];
    for (int i = 0; i < CFG_ALIAS_MAX; i++)
    {
        memset(names[i], 'a', CFG_NAME_MAX);
        names[i][CFG_NAME_MAX] = 0;
        e[i].f = 100000 + i * 10; /* 6 位频率=最坏体 */
        e[i].n = names[i];
    }
    char buf[CFG_ALIAS_JSON_CAP];
    size_t crcOff = 0;
    long n = cfgBuildFmJson(buf, CFG_ALIAS_JSON_CAP, 7, e, CFG_ALIAS_MAX, &crcOff);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_TRUE(n <= CFG_ALIAS_JSON_CAP - 8);
    TEST_ASSERT_TRUE(n > CFG_BAND_JSON_CAP); /* 120×48 已超旧 8KB 门 */
    long nOld = cfgBuildFmJson(buf, CFG_BAND_JSON_CAP, 7, e, CFG_ALIAS_MAX, &crcOff);
    TEST_ASSERT_EQUAL_INT(-1, nOld);
}

void test_utf8_strict_alias(void)
{
    TEST_ASSERT_TRUE(cfgValidUtf8Strict("中国之声", CFG_NAME_MAX));
    TEST_ASSERT_TRUE(cfgValidUtf8Strict("A-Z 0-9", CFG_NAME_MAX));
    TEST_ASSERT_FALSE(cfgValidUtf8Strict("\xE0\x80\x80", CFG_NAME_MAX)); /* 过长 3B */
    TEST_ASSERT_FALSE(cfgValidUtf8Strict("\xED\xA0\x80", CFG_NAME_MAX)); /* 代理区 */
    TEST_ASSERT_FALSE(cfgValidUtf8Strict("\xF4\x90\x80\x80", CFG_NAME_MAX)); /* >U+10FFFF */
    TEST_ASSERT_FALSE(cfgValidUtf8Strict("\xC1\x80", CFG_NAME_MAX)); /* 过长 2B */
    TEST_ASSERT_FALSE(cfgValidUtf8Strict("a\x01" "b", CFG_NAME_MAX));
    TEST_ASSERT_TRUE(cfgValidNameStrict("中国之声", CFG_NAME_MAX));
    TEST_ASSERT_FALSE(cfgValidNameStrict("", CFG_NAME_MAX));
}

void test_crc32_vectors(void)
{
    TEST_ASSERT_EQUAL_UINT32(0xCBF43926u, configCrc32((const uint8_t *)"123456789", 9));
    /* 自产向量：完整输入字节 hex 转义（期望值独立生成） */
    static const unsigned char catVec[] = {
        0x7b, 0x22, 0x73, 0x63, 0x68, 0x65, 0x6d, 0x61, 0x56, 0x65, 0x72, 0x22, 0x3a, 0x31, 0x2c, 0x22, 0x69, 0x64, 0x22, 0x3a, 0x31, 0x2c, 0x22, 0x73, 0x74, 0x22, 0x3a, 0x5b, 0x7b, 0x22, 0x69, 0x64, 0x22, 0x3a, 0x31, 0x2c, 0x22, 0x6e, 0x61, 0x6d, 0x65, 0x22, 0x3a, 0x22, 0xe5, 0x8f, 0xb0, 0x41, 0x22, 0x2c, 0x22, 0x75, 0x72, 0x6c, 0x22, 0x3a, 0x22, 0x68, 0x74, 0x74, 0x70, 0x3a, 0x2f, 0x2f, 0x61, 0x2f, 0x31, 0x22, 0x2c, 0x22, 0x73, 0x74, 0x61, 0x74, 0x75, 0x73, 0x22, 0x3a, 0x31, 0x7d, 0x2c, 0x7b, 0x22, 0x69, 0x64, 0x22, 0x3a, 0x32, 0x2c, 0x22, 0x6e, 0x61, 0x6d, 0x65, 0x22, 0x3a, 0x22, 0xe5, 0x8f, 0xb0, 0x42, 0x22, 0x2c, 0x22, 0x75, 0x72, 0x6c, 0x22, 0x3a, 0x22, 0x68, 0x74, 0x74, 0x70, 0x3a, 0x2f, 0x2f, 0x61, 0x2f, 0x32, 0x22, 0x2c, 0x22, 0x73, 0x74, 0x61, 0x74, 0x75, 0x73, 0x22, 0x3a, 0x32, 0x7d, 0x2c, 0x7b, 0x22, 0x69, 0x64, 0x22, 0x3a, 0x33, 0x2c, 0x22, 0x6e, 0x61, 0x6d, 0x65, 0x22, 0x3a, 0x22, 0xe5, 0x8f, 0xb0, 0x43, 0x22, 0x2c, 0x22, 0x75, 0x72, 0x6c, 0x22, 0x3a, 0x22, 0x68, 0x74, 0x74, 0x70, 0x3a, 0x2f, 0x2f, 0x61, 0x2f, 0x33, 0x22, 0x2c, 0x22, 0x73, 0x74, 0x61, 0x74, 0x75, 0x73, 0x22, 0x3a, 0x33, 0x7d, 0x5d, 0x7d
    };
    TEST_ASSERT_EQUAL_UINT32(0x0757849Du, configCrc32(catVec, sizeof(catVec)));
    TEST_ASSERT_EQUAL_UINT32(0x0757849Du, configCrc32Update(configCrc32Update(0, catVec, 10), catVec + 10, sizeof(catVec) - 10));
}

void test_crc8(void)
{
    TEST_ASSERT_EQUAL_HEX8(0xF4, configCrc8((const uint8_t *)"123456789", 9));
}

void test_validate(void)
{
    TEST_ASSERT_TRUE(cfgValidUtf8("中国之声", CFG_NAME_MAX));
    TEST_ASSERT_TRUE(cfgValidUtf8("a;b,c:d\"e\\f", CFG_NAME_MAX));
    TEST_ASSERT_FALSE(cfgValidUtf8("\xE4\xB8", CFG_NAME_MAX));
    TEST_ASSERT_FALSE(cfgValidUtf8("\xC0\x80", CFG_NAME_MAX));
    TEST_ASSERT_FALSE(cfgValidUtf8("a\x01" "b", CFG_NAME_MAX));
    char big[CFG_NAME_MAX + 2]; memset(big, 97, CFG_NAME_MAX + 1); big[CFG_NAME_MAX + 1] = 0;
    TEST_ASSERT_FALSE(cfgValidUtf8(big, CFG_NAME_MAX));
    TEST_ASSERT_FALSE(cfgValidName("", CFG_NAME_MAX));
    TEST_ASSERT_TRUE(cfgValidUrl("http://a.b/c", CFG_URL_MAX));
    TEST_ASSERT_TRUE(cfgValidUrl("https://x.y:80/p?q=1", CFG_URL_MAX));
    TEST_ASSERT_FALSE(cfgValidUrl("ftp://x", CFG_URL_MAX));
    TEST_ASSERT_FALSE(cfgValidUrl("http://a b", CFG_URL_MAX));
    TEST_ASSERT_EQUAL_INT(0, cfgCheckFreq(97400, 87000, 108000, 0));
    TEST_ASSERT_EQUAL_INT(1, cfgCheckFreq(109000, 87000, 108000, 0));
    TEST_ASSERT_EQUAL_INT(2, cfgCheckFreq(97405, 87000, 108000, 10));
    TEST_ASSERT_FALSE(cfgValidStatus(4));
    TEST_ASSERT_TRUE(cfgValidStatus(3));
}

void test_manifest_roundtrip(void)
{
    char buf[512]; size_t crcOff;
    ConfigManifestCat cats[1] = {{1, "默认", "e2_g17_cat1.json", 273, 2147483647u}};
    long n = cfgBuildManifest(buf, sizeof(buf), 2, 17, cats, 1, &crcOff);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_EQUAL_UINT8(48, buf[crcOff]); /* 占位字符 0 */
    /* 占位形式 CRC：Python zlib 独立期望 3434019281 */
    TEST_ASSERT_EQUAL_UINT32(0xCCAEF9D1u, configCrc32((const uint8_t *)buf, (size_t)n));
    uint32_t got = configCrc32((const uint8_t *)buf, (size_t)n);
    cfgManifestBackfillCrc(buf, crcOff, got);
    uint32_t stored = 0;
    TEST_ASSERT_EQUAL_INT(0, cfgVerifyCrcField(buf, (size_t)n, &stored));
    TEST_ASSERT_EQUAL_UINT32(got, stored);
    buf[n / 2] ^= 0x20;
    TEST_ASSERT_EQUAL_INT(1, cfgVerifyCrcField(buf, (size_t)n, &stored));
}

typedef struct MemSink { char buf[4096]; size_t n; } MemSink;
static int memPutFn(void *ctx, const char *b, size_t n)
{ MemSink *m = (MemSink *)ctx; if (m->n + n >= sizeof(m->buf)) return -1;
  memcpy(m->buf + m->n, b, n); m->n += n; m->buf[m->n] = 0; return 0; }

void test_cat_json_write(void)
{
    MemSink ms; ms.n = 0; ms.buf[0] = 0;
    ConfigOut out = {memPutFn, &ms};
    NetStationRec st[2] = {};
    st[0].id = 1; snprintf(st[0].name, sizeof(st[0].name), "台A"); snprintf(st[0].url, sizeof(st[0].url), "http://a/1"); st[0].status = 1;
    st[1].id = 2; snprintf(st[1].name, sizeof(st[1].name), "a;b,c:d\"e\\f"); snprintf(st[1].url, sizeof(st[1].url), "https://e.f"); st[1].status = 3;
    long n = cfgWriteCatJson(&out, 1, st, 2);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_TRUE(strstr(ms.buf, "{\"schemaVer\":1,\"id\":1,\"st\":[") == ms.buf);
    /* 转义输出：引号与反斜杠各加反斜杠 */
    TEST_ASSERT_TRUE(strstr(ms.buf, "a;b,c:d\\\"e\\\\f") != NULL);
    TEST_ASSERT_EQUAL_INT(125, ms.buf[ms.n - 1]);
}

void test_filename_parse(void)
{
    uint16_t ep, id; uint32_t gen;
    TEST_ASSERT_TRUE(cfgParseCatFileName("e2_g17_cat1.json", &ep, &gen, &id));
    TEST_ASSERT_EQUAL_UINT16(2, ep); TEST_ASSERT_EQUAL_UINT32(17, gen); TEST_ASSERT_EQUAL_UINT16(1, id);
    TEST_ASSERT_TRUE(cfgParseCatFileName("e65534_g4294967295_cat65535.json", &ep, &gen, &id));
    TEST_ASSERT_FALSE(cfgParseCatFileName("e0_g1_cat1.json", &ep, &gen, &id));
    TEST_ASSERT_FALSE(cfgParseCatFileName("e02_g1_cat1.json", &ep, &gen, &id));
    TEST_ASSERT_FALSE(cfgParseCatFileName("e2_g1_cat1.jsonx", &ep, &gen, &id));
    TEST_ASSERT_FALSE(cfgParseCatFileName("x2_g1_cat1.json", &ep, &gen, &id));
    TEST_ASSERT_FALSE(cfgParseCatFileName("e2_gx_cat1.json", &ep, &gen, &id));
    TEST_ASSERT_FALSE(cfgParseCatFileName("e2_g1_cat1", &ep, &gen, &id));
}

static int feedAll(ConfigScan *sc, const char *s)
{ int r = 0; size_t L = strlen(s);
  for (size_t i = 0; i < L && r == 0; i += 3) r = cfgScanFeed(sc, s + i, (L - i < 3) ? (L - i) : 3);
  return r; }

static void makeCat(char *buf, size_t cap, int esc)
{
    /* esc=1 的 nm 是"JSON 已转义"文本（合法 JSON 片段），直插输出
     * （初版误插原始名，含未转义引号=坏夹具——扫描器行为实为正确） */
    const char *nm = esc ? "a;b,c:d\\\"e\\\\f" : "台B";
    snprintf(buf, cap,
        "{\"schemaVer\":1,\"id\":1,\"st\":[{\"id\":1,\"name\":\"\xe5\x8f\xb0A\",\"url\":\"http://a/1\",\"status\":1},"
        "{\"id\":2,\"name\":\""
        "%s"
        "\",\"url\":\"http://a/2\",\"status\":2},{\"id\":3,\"name\":\"\xe5\x8f\xb0C\",\"url\":\"http://a/3\",\"status\":3}]}"
        , nm);
}

void test_scan_page(void)
{
    char cat[512]; makeCat(cat, sizeof(cat), 0);
    NetStationRec out[2]; int n = 0; ConfigScan sc;
    cfgScanInit(&sc, CFG_SCAN_PAGE, 1, 2, 0, 0, out, &n);
    feedAll(&sc, cat);
    TEST_ASSERT_FALSE(sc.res.err);
    TEST_ASSERT_EQUAL_INT(2, n);
    TEST_ASSERT_EQUAL_INT(3, sc.res.totalSeen);
    TEST_ASSERT_EQUAL_UINT16(2, out[0].id);
    TEST_ASSERT_EQUAL_STRING("台B", out[0].name);
    TEST_ASSERT_EQUAL_UINT16(3, out[1].id);
}

void test_scan_one_id(void)
{
    char cat[512]; makeCat(cat, sizeof(cat), 0);
    NetStationRec one; int n = 0; ConfigScan sc;
    cfgScanInit(&sc, CFG_SCAN_ONE_ID, 0, 0, 2, 0, &one, &n);
    int r = feedAll(&sc, cat);
    TEST_ASSERT_EQUAL_INT(1, r);
    TEST_ASSERT_EQUAL_UINT16(2, one.id);
    TEST_ASSERT_EQUAL_STRING("台B", one.name);
    TEST_ASSERT_EQUAL_STRING("http://a/2", one.url);
    TEST_ASSERT_EQUAL_UINT8(2, one.status);
}

void test_scan_esc_and_err(void)
{
    char cat[512]; makeCat(cat, sizeof(cat), 1);
    NetStationRec one; int n = 0; ConfigScan sc;
    cfgScanInit(&sc, CFG_SCAN_ONE_ID, 0, 0, 2, 0, &one, &n);
    feedAll(&sc, cat);
    TEST_ASSERT_FALSE(sc.res.err);
    TEST_ASSERT_EQUAL_STRING("a;b,c:d\"e\\f", one.name);
    /* 畸形：未知键 */
    ConfigScan sc3; NetStationRec o3; int n3 = 0;
    cfgScanInit(&sc3, CFG_SCAN_PAGE, 0, 8, 0, 0, &o3, &n3);
    feedAll(&sc3, "{\"schemaVer\":1,\"st\":[{\"zz\":1,\"id\":1,\"name\":\"a\",\"url\":\"b\",\"status\":1}]}");
    TEST_ASSERT_TRUE(sc3.res.err);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_crc32_vectors);
    RUN_TEST(test_band_json_worstcase_60);
    RUN_TEST(test_alias_json_capacity_120);
    RUN_TEST(test_utf8_strict_alias);
    RUN_TEST(test_crc8);
    RUN_TEST(test_validate);
    RUN_TEST(test_manifest_roundtrip);
    RUN_TEST(test_cat_json_write);
    RUN_TEST(test_filename_parse);
    RUN_TEST(test_scan_page);
    RUN_TEST(test_scan_one_id);
    RUN_TEST(test_scan_esc_and_err);
    return UNITY_END();
}