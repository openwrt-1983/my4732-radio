/**
 * @file test_main.cpp
 * @brief WiFi 凭据仓纯逻辑单元测试（native + Unity；docs/WiFi配网方案.md §11.1）
 *
 * 覆盖：空仓取数、去重置顶、满 3 淘汰、清空、skip 标志、容量边界（SSID 32B/密码 63B）。
 * 运行：pio test -e native -f test_wifistorelogic
 */
#include <string.h>
#include <unity.h>
#include "../../../../lib/WifiCreds/WifiStoreLogic.h"

static WifiStoreData d;

void setUp(void) { wstoreClear(&d); }
void tearDown(void) {}

/* ---- 空仓：count=0，取任意下标失败 ---- */
void test_empty(void)
{
    TEST_ASSERT_EQUAL_UINT8(0, d.n);
    char s[33], p[64];
    TEST_ASSERT_FALSE(wstoreGet(&d, 0, s, sizeof(s), p, sizeof(p)));
}

/* ---- 基础插入与最近优先序 ---- */
void test_put_order(void)
{
    TEST_ASSERT_EQUAL_INT(0, wstorePut(&d, "home", "12345678"));
    TEST_ASSERT_EQUAL_INT(0, wstorePut(&d, "office", "87654321"));
    TEST_ASSERT_EQUAL_UINT8(2, d.n);
    char s[33], p[64];
    TEST_ASSERT_TRUE(wstoreGet(&d, 0, s, sizeof(s), p, sizeof(p)));
    TEST_ASSERT_EQUAL_STRING("office", s); /* 最近配置在 [0] */
    TEST_ASSERT_TRUE(wstoreGet(&d, 1, s, sizeof(s), p, sizeof(p)));
    TEST_ASSERT_EQUAL_STRING("home", s);
    TEST_ASSERT_FALSE(wstoreGet(&d, 2, s, sizeof(s), p, sizeof(p)));
}

/* ---- 同名去重：改密码并置顶，不新增组 ---- */
void test_dedupe_update(void)
{
    wstorePut(&d, "a", "11111111");
    wstorePut(&d, "b", "22222222");
    wstorePut(&d, "a", "33333333"); /* a 已存在 → 改密+置顶 */
    TEST_ASSERT_EQUAL_UINT8(2, d.n);
    char s[33], p[64];
    TEST_ASSERT_TRUE(wstoreGet(&d, 0, s, sizeof(s), p, sizeof(p)));
    TEST_ASSERT_EQUAL_STRING("a", s);
    TEST_ASSERT_EQUAL_STRING("33333333", p);
    TEST_ASSERT_TRUE(wstoreGet(&d, 1, s, sizeof(s), p, sizeof(p)));
    TEST_ASSERT_EQUAL_STRING("b", s);
}

/* ---- 满员插入：淘汰末位（容量参数化；v2 CAP=5） ---- */
void test_evict_last(void)
{
    TEST_ASSERT_EQUAL_INT(5, WSTORE_CAP); /* 用户决策点 2：容量 5 */
    char nm[8], pw[16];
    for (int i = 0; i < WSTORE_CAP + 1; i++)
    {
        snprintf(nm, sizeof(nm), "n%d", i);
        snprintf(pw, sizeof(pw), "%08d", i);
        wstorePut(&d, nm, pw);
    }
    TEST_ASSERT_EQUAL_UINT8(WSTORE_CAP, d.n); /* 满员不超容 */
    char s[33], p[64];
    /* 最旧 n0 被淘汰；最新 n5 在顶 */
    TEST_ASSERT_TRUE(wstoreGet(&d, 0, s, sizeof(s), p, sizeof(p)));
    TEST_ASSERT_EQUAL_STRING("n5", s);
    TEST_ASSERT_FALSE(wstoreGet(&d, WSTORE_CAP, s, sizeof(s), p, sizeof(p)));
    TEST_ASSERT_TRUE(wstoreGet(&d, WSTORE_CAP - 1, s, sizeof(s), p, sizeof(p)));
    TEST_ASSERT_EQUAL_STRING("n1", s); /* n0 已淘汰 */
}

/* ---- 同名满员更新：置顶且不淘汰 ---- */
void test_dedupe_at_cap(void)
{
    wstorePut(&d, "a", "11111111");
    wstorePut(&d, "b", "22222222");
    wstorePut(&d, "c", "33333333");
    wstorePut(&d, "c", "99999999"); /* 已是 [0]：仅改密 */
    TEST_ASSERT_EQUAL_UINT8(3, d.n);
    char s[33], p[64];
    wstoreGet(&d, 0, s, sizeof(s), p, sizeof(p));
    TEST_ASSERT_EQUAL_STRING("99999999", p);
}

/* ---- 清空回到首次引导态 ---- */
void test_clear(void)
{
    wstorePut(&d, "a", "11111111");
    wstoreSetSkip(&d, true);
    wstoreClear(&d);
    TEST_ASSERT_EQUAL_UINT8(0, d.n);
    TEST_ASSERT_FALSE(d.skip);
}

/* ---- skip 标志独立存取 ---- */
void test_skip(void)
{
    TEST_ASSERT_FALSE(d.skip);
    wstoreSetSkip(&d, true);
    TEST_ASSERT_TRUE(d.skip);
    wstorePut(&d, "a", "11111111"); /* 配网成功写凭据不清 skip（skip 由成功路径单独清） */
    TEST_ASSERT_TRUE(d.skip);
}

/* ---- 边界容量：SSID 32B / 密码 63B 可存；超限拒绝 ---- */
void test_bounds(void)
{
    char s33[33], p64[64];
    memset(s33, 'S', 32); s33[32] = 0;
    memset(p64, 'P', 63); p64[63] = 0;
    TEST_ASSERT_EQUAL_INT(0, wstorePut(&d, s33, p64));
    char s[64], p[80];
    TEST_ASSERT_TRUE(wstoreGet(&d, 0, s, sizeof(s), p, sizeof(p)));
    TEST_ASSERT_EQUAL_STRING(s33, s);
    TEST_ASSERT_EQUAL_STRING(p64, p);

    char s34[34];
    memset(s34, 'S', 33); s34[33] = 0;
    TEST_ASSERT_EQUAL_INT(-1, wstorePut(&d, s34, p64)); /* SSID 超限 */
    TEST_ASSERT_EQUAL_INT(-1, wstorePut(&d, "", p64));  /* SSID 空 */
    char p65[65];
    memset(p65, 'P', 64); p65[64] = 0;
    TEST_ASSERT_EQUAL_INT(-1, wstorePut(&d, s33, p65)); /* 密码超限 */
}

/* ---- 门户管理：Del / Top（v2） ---- */
void test_del_top(void)
{
    wstorePut(&d, "a", "11111111");
    wstorePut(&d, "b", "22222222");
    wstorePut(&d, "c", "33333333");
    /* puts a,b,c → [c,b,a]（最近优先=前插） */
    TEST_ASSERT_TRUE(wstoreDel(&d, 1)); /* 删 b → [c,a] */
    TEST_ASSERT_EQUAL_UINT8(2, d.n);
    char s[33], p[64];
    wstoreGet(&d, 1, s, sizeof(s), p, sizeof(p));
    TEST_ASSERT_EQUAL_STRING("a", s);
    TEST_ASSERT_FALSE(wstoreDel(&d, 9)); /* 越界 */

    wstorePut(&d, "z", "99999999"); /* [z,c,a] */
    TEST_ASSERT_TRUE(wstoreTop(&d, 2)); /* a 置顶 → [a,z,c] */
    wstoreGet(&d, 0, s, sizeof(s), p, sizeof(p));
    TEST_ASSERT_EQUAL_STRING("a", s);
    wstoreGet(&d, 1, s, sizeof(s), p, sizeof(p));
    TEST_ASSERT_EQUAL_STRING("z", s);
    TEST_ASSERT_FALSE(wstoreTop(&d, 0)); /* 已在顶 */
    TEST_ASSERT_FALSE(wstoreTop(&d, 7)); /* 越界 */
}

/* ---- wstoreClipUtf8（WiFi设置方案 §4.1）：ASCII 恰好与超长 ---- */
void test_clip_utf8_ascii_fit(void)
{
    char dst[8];
    TEST_ASSERT_EQUAL_UINT(6, wstoreClipUtf8(dst, 7, "office")); /* 未截断 */
    TEST_ASSERT_EQUAL_STRING("office", dst);
    TEST_ASSERT_EQUAL_UINT(6, wstoreClipUtf8(dst, 7, "office5Gextra")); /* 截到 cap-1 */
    TEST_ASSERT_EQUAL_STRING("office", dst);
}

/* ---- 中文劈边界：回退到整字符（27B 上限场景） ---- */
void test_clip_utf8_cjk_split(void)
{
    char dst[28];
    /* 9 个汉字=27B，cap=28 恰好完整；10 个汉字=30B 劈在第 10 字第 1 字节 → 整弃 */
    const char *nine = "一二三四五六七八九";
    const char *ten = "一二三四五六七八九十";
    TEST_ASSERT_EQUAL_UINT(27, wstoreClipUtf8(dst, sizeof(dst), ten));
    TEST_ASSERT_EQUAL_STRING(nine, dst);
}

/* ---- 4 字节 emoji 整弃 ---- */
/* ===== 在场过滤（docs/WiFi择优连接方案.md v1.1 §2.1）===== */
void test_present_all_match_keeps_order(void)
{
    WifiStoreData d = {};
    wstorePut(&d, "AAA", "p1");
    wstorePut(&d, "BBB", "p2"); /* put 置顶 → [0]=BBB [1]=AAA（仓序=用户优先序） */
    const char scan[3][WSTORE_SSID_MAX + 1] = {"AAA", "BBB", "CCC"};
    uint8_t kept[WSTORE_CAP];
    uint8_t k = wstoreFilterPresent(&d, scan, 3, kept, WSTORE_CAP);
    TEST_ASSERT_EQUAL_UINT8(2, k);
    TEST_ASSERT_EQUAL_UINT8(0, kept[0]); /* BBB（仓[0]=用户优先序第一） */
    TEST_ASSERT_EQUAL_UINT8(1, kept[1]); /* AAA（仓[1]） */
}
void test_present_partial_filters_missing(void)
{
    WifiStoreData d = {};
    wstorePut(&d, "AAA", "p1");
    wstorePut(&d, "BBB", "p2"); /* [0]=BBB [1]=AAA */
    const char scan[1][WSTORE_SSID_MAX + 1] = {"AAA"}; /* 只有 AAA 在场 */
    uint8_t kept[WSTORE_CAP];
    uint8_t k = wstoreFilterPresent(&d, scan, 1, kept, WSTORE_CAP);
    TEST_ASSERT_EQUAL_UINT8(1, k);
    TEST_ASSERT_EQUAL_UINT8(1, kept[0]); /* 剔除不在场的 BBB（仓[0]），保仓[1]=AAA */
}
void test_present_none_match(void)
{
    WifiStoreData d = {};
    wstorePut(&d, "AAA", "p1");
    const char scan[2][WSTORE_SSID_MAX + 1] = {"XXX", "YYY"};
    uint8_t kept[WSTORE_CAP];
    TEST_ASSERT_EQUAL_UINT8(0, wstoreFilterPresent(&d, scan, 2, kept, WSTORE_CAP));
}
void test_present_case_sensitive(void)
{
    WifiStoreData d = {};
    wstorePut(&d, "AAA", "p1");
    const char scan[1][WSTORE_SSID_MAX + 1] = {"aaa"}; /* 大小写敏感=不匹配 */
    uint8_t kept[WSTORE_CAP];
    TEST_ASSERT_EQUAL_UINT8(0, wstoreFilterPresent(&d, scan, 1, kept, WSTORE_CAP));
}
void test_present_hidden_and_empty_ssid_skipped(void)
{
    WifiStoreData d = {};
    wstorePut(&d, "AAA", "p1");
    const char scan[2][WSTORE_SSID_MAX + 1] = {"", "\xff\xfe"}; /* 空/野字节 SSID 不参与 */
    uint8_t kept[WSTORE_CAP];
    TEST_ASSERT_EQUAL_UINT8(0, wstoreFilterPresent(&d, scan, 2, kept, WSTORE_CAP));
}
void test_present_cap_clamp(void)
{
    WifiStoreData d = {};
    wstorePut(&d, "AAA", "p1");
    wstorePut(&d, "BBB", "p2");
    const char scan[2][WSTORE_SSID_MAX + 1] = {"AAA", "BBB"};
    uint8_t kept[1]; /* keptCap=1：只收仓序第一条 */
    uint8_t k = wstoreFilterPresent(&d, scan, 2, kept, 1);
    TEST_ASSERT_EQUAL_UINT8(1, k);
    TEST_ASSERT_EQUAL_UINT8(0, kept[0]);
}
void test_present_null_args(void)
{
    WifiStoreData d = {};
    uint8_t kept[WSTORE_CAP];
    const char scan[1][WSTORE_SSID_MAX + 1] = {"AAA"};
    TEST_ASSERT_EQUAL_UINT8(0, wstoreFilterPresent(NULL, scan, 1, kept, WSTORE_CAP));
    TEST_ASSERT_EQUAL_UINT8(0, wstoreFilterPresent(&d, NULL, 1, kept, WSTORE_CAP));
    TEST_ASSERT_EQUAL_UINT8(0, wstoreFilterPresent(&d, scan, 1, NULL, WSTORE_CAP));
}

void test_clip_utf8_emoji(void)
{
    char dst[28];
    /* 9 汉字(27B)+4B emoji=31B：cap28 劈在 emoji 第 1 字节后？27B 已满 → emoji 首字节进不来；
     * 改 8 汉字(24B)+emoji(4B)=28B，cap=28 → 截 27B 劈在 emoji 内部 → 回退整弃=24B */
    const char *src = "一二三四五六七八\xF0\x9F\x98\x80";
    TEST_ASSERT_EQUAL_UINT(24, wstoreClipUtf8(dst, sizeof(dst), src));
    TEST_ASSERT_EQUAL_STRING("一二三四五六七八", dst);
}

/* ---- 完整序列在限内不回退；空串/极小 cap ---- */
void test_clip_utf8_no_trim(void)
{
    char dst[28];
    TEST_ASSERT_EQUAL_UINT(27, wstoreClipUtf8(dst, sizeof(dst), "一二三四五六七八九"));
    TEST_ASSERT_EQUAL_STRING("一二三四五六七八九", dst);
    char s1[1];
    TEST_ASSERT_EQUAL_UINT(0, wstoreClipUtf8(s1, 1, "abc")); /* cap=1 → 空串 */
    TEST_ASSERT_EQUAL_STRING("", s1);
}

/* ---- 边界：恰好 cap-1 字节全 ASCII；GBK 宽容不崩 ---- */
void test_clip_utf8_edge(void)
{
    char dst[28];
    char src[40];
    memset(src, 'a', 39);
    src[39] = 0;
    TEST_ASSERT_EQUAL_UINT(27, wstoreClipUtf8(dst, sizeof(dst), src));
    dst[27] = 0;
    TEST_ASSERT_EQUAL_STRING("aaaaaaaaaaaaaaaaaaaaaaaaaaa", dst);
    /* 非法/GBK 字节宽容语义：不截断时原样透传（不动内容） */
    const char *gbk = "ab\xB0\xA1";
    char gd[8];
    TEST_ASSERT_EQUAL_UINT(4, wstoreClipUtf8(gd, sizeof(gd), gbk));
    TEST_ASSERT_EQUAL_MEMORY("ab\xB0\xA1", gd, 4);
    /* 截断点落在 GBK 字节对内：\xB0/\xA1 均似续字节 → 回退吞到 'a'（宽容不崩不越界） */
    TEST_ASSERT_EQUAL_UINT(1, wstoreClipUtf8(gd, 4, gbk));
    TEST_ASSERT_EQUAL_STRING("a", gd);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_empty);
    RUN_TEST(test_put_order);
    RUN_TEST(test_dedupe_update);
    RUN_TEST(test_evict_last);
    RUN_TEST(test_dedupe_at_cap);
    RUN_TEST(test_clear);
    RUN_TEST(test_skip);
    RUN_TEST(test_bounds);
    RUN_TEST(test_del_top);
    RUN_TEST(test_clip_utf8_ascii_fit);
    RUN_TEST(test_clip_utf8_cjk_split);
    RUN_TEST(test_clip_utf8_emoji);
    RUN_TEST(test_clip_utf8_no_trim);
    RUN_TEST(test_clip_utf8_edge);
    RUN_TEST(test_present_all_match_keeps_order);
    RUN_TEST(test_present_partial_filters_missing);
    RUN_TEST(test_present_none_match);
    RUN_TEST(test_present_case_sensitive);
    RUN_TEST(test_present_hidden_and_empty_ssid_skipped);
    RUN_TEST(test_present_cap_clamp);
    RUN_TEST(test_present_null_args);
    return UNITY_END();
}
