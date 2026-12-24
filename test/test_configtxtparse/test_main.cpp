/**
 * @file test_main.cpp
 * @brief 配置文本（MINI4732-config.txt 交流格式）解析器单元测试（native + Unity）
 *
 * 夹具 test/samples/config_share.txt = 用户提供的真实分享文本（含脏数据）+ 头部 ssid/pass 行。
 * 预期数值与 tools/gen_net_config.py 对同源文本的历史产出一致（cat0=96、cat1 整类归零、
 * cat2=11 → 共 107 台；FM 表 67 条含 1 修正 2 重复）。
 * 运行：pio test -e native -f test_configtxtparse
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unity.h>
#include "../../../../lib/ConfigStore/ConfigTxtParse.h"
#include "../../../../lib/ConfigStore/ConfigValidate.h"

void setUp(void) {}
void tearDown(void) {}

static char *load_sample(const char *name)
{
    static const char *cand[] = {
        "test/samples/%s", "../../test/samples/%s", "../../../test/samples/%s",
    };
    char path[512];
    for (int i = 0; i < 3; i++)
    {
        snprintf(path, sizeof(path), cand[i], name);
        FILE *f = fopen(path, "rb");
        if (!f)
            continue;
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        char *buf = (char *)malloc(sz + 1);
        size_t got = fread(buf, 1, sz, f);
        fclose(f);
        buf[got] = 0;
        return buf;
    }
    return NULL;
}

/* ---- 收集器 ---- */
#define MAX_CATS 8
static NetStationRec g_cats[MAX_CATS][CFG_STN_MAX];
static char g_catNames[MAX_CATS][64];
static int g_catN, g_catCnt[MAX_CATS];
static char g_reportBuf[8192];
static int g_reportLines;
static NetStationRec g_st[CFG_STN_MAX];
static CtxFmName g_fm[CTX_FM_MAX];
static CtxSummary g_lastSum;

static void onCat(void *user, const char *name, const NetStationRec *st, int n)
{
    (void)user;
    if (g_catN >= MAX_CATS || n > CFG_STN_MAX)
        return;
    memcpy(g_cats[g_catN], st, sizeof(NetStationRec) * n);
    snprintf(g_catNames[g_catN], sizeof(g_catNames[0]), "%s", name);
    g_catCnt[g_catN] = n;
    g_catN++;
}
static void onReport(void *user, const char *line)
{
    (void)user;
    if (g_reportLines < 60)
    {
        strncat(g_reportBuf, line, sizeof(g_reportBuf) - strlen(g_reportBuf) - 2);
        strncat(g_reportBuf, "\n", sizeof(g_reportBuf) - strlen(g_reportBuf) - 1);
    }
    g_reportLines++;
}

static void runText(const char *text)
{
    g_catN = 0;
    g_reportLines = 0;
    g_reportBuf[0] = 0;
    CtxParser p;
    ctxParserInit(&p, onCat, onReport, NULL, g_st, g_fm);
    const char *q = text;
    char line[8192];
    while (*q)
    {
        const char *e = strchr(q, '\n');
        size_t L = e ? (size_t)(e - q) : strlen(q);
        if (L >= sizeof(line))
            L = sizeof(line) - 1;
        memcpy(line, q, L);
        line[L] = 0;
        ctxFeedLine(&p, line);
        if (!e)
            break;
        q = e + 1;
    }
    g_lastSum = p.sum;
}

static const NetStationRec *findSt(const char *cat, const char *name)
{
    for (int c = 0; c < g_catN; c++)
        if (strcmp(g_catNames[c], cat) == 0)
            for (int i = 0; i < g_catCnt[c]; i++)
                if (strcmp(g_cats[c][i].name, name) == 0)
                    return &g_cats[c][i];
    return NULL;
}

static const CtxFmName *findFm(uint32_t freq)
{
    for (int i = 0; i < g_lastSum.fmN; i++)
        if (g_fm[i].freqKhz == freq)
            return &g_fm[i];
    return NULL;
}

/* ---- 真实夹具 ---- */
void test_sample_summary(void)
{
    char *txt = load_sample("config_share.txt");
    TEST_ASSERT_NOT_NULL_MESSAGE(txt, "夹具 config_share.txt 缺失");
    runText(txt);
    free(txt);

    /* 杂七杂八与默认逐行相同 → 整类归零；成活 2 类 */
    TEST_ASSERT_EQUAL_INT(2, g_catN);
    TEST_ASSERT_EQUAL_STRING("默认", g_catNames[0]);
    TEST_ASSERT_EQUAL_STRING("大猫电台", g_catNames[1]);
    /* 台数：cat0=100 行 − 4 类内重复 = 96；cat2=11 */
    TEST_ASSERT_EQUAL_INT(96, g_catCnt[0]);
    TEST_ASSERT_EQUAL_INT(11, g_catCnt[1]);
}

void test_sample_summary_struct(void)
{
    char *txt = load_sample("config_share.txt");
    TEST_ASSERT_NOT_NULL(txt);
    runText(txt);
    free(txt);
    TEST_ASSERT_EQUAL_INT(4, g_lastSum.wifiIgnored);  /* ssid/pass×4 忽略 */
    TEST_ASSERT_EQUAL_INT(67, g_lastSum.fmN);         /* 69 条 − 2 频率重复 */
    TEST_ASSERT_EQUAL_INT(1, g_lastSum.fmFixed);      /* 1080 → 108000 */
    TEST_ASSERT_EQUAL_INT(2, g_lastSum.fmDup);        /* 98600 / 105500 */
    TEST_ASSERT_EQUAL_INT(0, g_lastSum.fmDropped);
    TEST_ASSERT_EQUAL_INT(8, g_lastSum.stDupInCat);   /* cat0 4（CNR-11/凤凰×2/顺德）+ cat1 4（同批重复对，按原始行计） */
    TEST_ASSERT_EQUAL_INT(96, g_lastSum.stDupCross);  /* cat1 全部行 */
    TEST_ASSERT_EQUAL_INT(1, g_lastSum.catZero);
    TEST_ASSERT_EQUAL_INT(2, g_lastSum.catsOut);
    TEST_ASSERT_EQUAL_INT(107, g_lastSum.stations);
    TEST_ASSERT_EQUAL_INT(0, g_lastSum.stBadLine);
    TEST_ASSERT_EQUAL_INT(0, g_lastSum.stTrunc);
}

void test_sample_dirty_data(void)
{
    char *txt = load_sample("config_share.txt");
    TEST_ASSERT_NOT_NULL(txt);
    runText(txt);
    free(txt);

    /* BOM+全角逗号行归一后与 ASCII 行 (name,url) 相同 → 去重为一份 */
    int fx = 0;
    for (int i = 0; i < g_catCnt[0]; i++)
        if (strcmp(g_cats[0][i].name, "凤凰中文") == 0)
            fx++;
    TEST_ASSERT_EQUAL_INT(1, fx);

    /* status 判定 */
    const NetStationRec *a = findSt("大猫电台", "大猫怀旧音乐");
    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_EQUAL_UINT8(3, a->status); /* 直流 → untested */
    TEST_ASSERT_EQUAL_STRING("http://183.220.53.251:7999/01", a->url);
    const NetStationRec *b = findSt("默认", "中国之声");
    TEST_ASSERT_NOT_NULL(b);
    TEST_ASSERT_EQUAL_UINT8(1, b->status); /* .m3u8 → hls */
    const NetStationRec *c = findSt("默认", "复兴电台");
    TEST_ASSERT_NOT_NULL(c);
    TEST_ASSERT_EQUAL_UINT8(1, c->status); /* chunklist → hls */
}

void test_sample_fm_table(void)
{
    char *txt = load_sample("config_share.txt");
    TEST_ASSERT_NOT_NULL(txt);
    runText(txt);
    free(txt);
    /* 升序首尾 + 修正条目 + 重复保留首条 */
    TEST_ASSERT_EQUAL_UINT32(87600, g_fm[0].freqKhz);
    TEST_ASSERT_EQUAL_UINT32(108000, g_fm[67 - 1].freqKhz);
    TEST_ASSERT_EQUAL_STRING("廊坊人民广播电台戏曲曲艺频道", g_fm[67 - 1].name);
    const CtxFmName *d = findFm(98600);
    TEST_ASSERT_NOT_NULL(d);
    TEST_ASSERT_EQUAL_STRING("大兴人民广播电台 阳光调频", d->name); /* 首条保留 */
    const CtxFmName *e2 = findFm(105500);
    TEST_ASSERT_NOT_NULL(e2);
    TEST_ASSERT_EQUAL_STRING("香河长书频道", e2->name);
    /* 排序单调 */
    for (int i = 1; i < g_lastSum.fmN; i++)
        TEST_ASSERT_TRUE(g_fm[i - 1].freqKhz < g_fm[i].freqKhz);
}

/* ---- 边界（合成文本） ---- */
void test_edges(void)
{
    char txt[32768];
    int off = snprintf(txt, sizeof(txt), "stationname = 97500=测试A，97600=测试B\n");
    off += snprintf(txt + off, sizeof(txt) - off,
                    "CATEGORY_NAME_0 = \"超类\"\nCATEGORY_CONTENT_0_START\n");
    for (int i = 0; i < 130; i++)
        off += snprintf(txt + off, sizeof(txt) - off, "台%03d,http://e.f/%d\n", i, i);
    off += snprintf(txt + off, sizeof(txt) - off,
                    "坏台,ftp://x\n无逗号行\n,http://空名\n名,\n");
    off += snprintf(txt + off, sizeof(txt) - off, "CATEGORY_CONTENT_0_END\n");
    runText(txt);

    /* 截断：单类 128 上限 */
    TEST_ASSERT_EQUAL_INT(1, g_catN);
    TEST_ASSERT_EQUAL_INT(CFG_STN_MAX, g_catCnt[0]);
    TEST_ASSERT_EQUAL_INT(2, g_lastSum.stTrunc);
    /* 非法行：ftp/无逗号/空名/空 URL → 跳过（stBadLine 只计字段非法与空段） */
    TEST_ASSERT_TRUE(g_lastSum.stBadLine >= 3);
    /* 全角逗号在 stationname 条目内归一为半角（不作分隔——忠实移植怪癖）：
     * 单条 name = "测试A,97600=测试B"，频点 97500 */
    TEST_ASSERT_EQUAL_INT(1, g_lastSum.fmN);
    TEST_ASSERT_EQUAL_UINT32(97500, g_fm[0].freqKhz);
    TEST_ASSERT_EQUAL_STRING("测试A,97600=测试B", g_fm[0].name);
}

/* ---- fmnames JSON 构建/CRC 往返 ---- */
void test_fm_json_roundtrip(void)
{
    char buf[2048];
    size_t crcOff;
    ConfigFmEntry e[2] = {{87600, "北京人民广播电台文艺广播"}, {108000, "廊坊台"}};
    long n = cfgBuildFmJson(buf, sizeof(buf), 7, e, 2, &crcOff);
    TEST_ASSERT_TRUE(n > 0);
    uint32_t crc = configCrc32((const uint8_t *)buf, (size_t)n);
    cfgManifestBackfillCrc(buf, crcOff, crc); /* 同款 10 位回填（逐字节） */
    uint32_t stored = 0;
    TEST_ASSERT_EQUAL_INT(0, cfgVerifyCrcField(buf, (size_t)n, &stored));
    TEST_ASSERT_EQUAL_UINT32(crc, stored);
    TEST_ASSERT_TRUE(strstr(buf, "\"names\":[{\"f\":87600,\"n\":") != NULL);
}

/* ---- 附录 N N-1：UTF-8 整字符截断（ctxClipUtf8） ----
 * 超长混合宽名经字节 snprintf 会劈开多字节字符 → cfgValidName 判非法 → 槽回退/重seed。
 * 断言：截后 ≤48B 且为合法 UTF-8（无孤立前导字节），与页面 clipUtf8 逐字节同语义。 */
static bool n_isValidUtf8(const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    while (*p)
    {
        if (*p < 0x80) { p++; continue; }
        int w = (*p & 0xE0) == 0xC0 ? 2 : (*p & 0xF0) == 0xE0 ? 3 : (*p & 0xF8) == 0xF0 ? 4 : 0;
        if (w == 0) return false; /* 孤立前导/续字节 */
        for (int k = 1; k < w; k++)
            if ((p[k] & 0xC0) != 0x80) return false;
        p += w;
    }
    return true;
}

void test_clip_utf8_long_names(void)
{
    /* FM 条目：46 ASCII + "汉唐"(6B) = 52B → 截 46B 整字符（"汉"放不下），合法 UTF-8 */
    char name[128];
    size_t off = 0;
    for (int i = 0; i < 46; i++) name[off++] = 'A';
    strcpy(name + off, "\xe6\xb1\x89\xe5\x94\x90"); /* 汉唐 */
    char text[256];
    snprintf(text, sizeof(text), "stationname = 97500=%s\n", name);
    runText(text);
    TEST_ASSERT_EQUAL_INT(1, g_lastSum.fmN);
    TEST_ASSERT_TRUE(strlen(g_fm[0].name) <= CFG_NAME_MAX);
    TEST_ASSERT_TRUE(n_isValidUtf8(g_fm[0].name));
    TEST_ASSERT_EQUAL_STRING("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA", g_fm[0].name);

    /* CATEGORY_NAME：48B 恰好（汉×16）不裁；+1 ASCII（49B）裁到 48B 且合法（48B 切点劈"汉"→弃整字符） */
    char big[64];
    off = 0;
    for (int i = 0; i < 16; i++) strcpy(big + off + i * 3, "\xe6\xb1\x89");
    big[48] = 0;
    snprintf(text, sizeof(text), "CATEGORY_NAME_0 = \x22%s\x22\nCATEGORY_CONTENT_0_START\nt,http://x/1\nCATEGORY_CONTENT_0_END\n", big);
    runText(text);
    TEST_ASSERT_EQUAL_INT(1, g_catN);
    TEST_ASSERT_EQUAL_INT(48, (int)strlen(g_catNames[0]));
    TEST_ASSERT_TRUE(n_isValidUtf8(g_catNames[0]));

    big[48] = 'X'; big[49] = 0; /* 49B */
    snprintf(text, sizeof(text), "CATEGORY_NAME_0 = \x22%s\x22\nCATEGORY_CONTENT_0_START\nt,http://x/1\nCATEGORY_CONTENT_0_END\n", big);
    runText(text);
    TEST_ASSERT_EQUAL_INT(1, g_catN);
    TEST_ASSERT_EQUAL_INT(48, (int)strlen(g_catNames[0]));
    TEST_ASSERT_TRUE(n_isValidUtf8(g_catNames[0]));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_sample_summary);
    RUN_TEST(test_sample_summary_struct);
    RUN_TEST(test_sample_dirty_data);
    RUN_TEST(test_sample_fm_table);
    RUN_TEST(test_edges);
    RUN_TEST(test_fm_json_roundtrip);
    RUN_TEST(test_clip_utf8_long_names);
    return UNITY_END();
}
