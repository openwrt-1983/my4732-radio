#include <string.h>
#include <unity.h>
#include "../../../../lib/WeatherCities/WeatherCities.h"

void setUp(void) {}
void tearDown(void) {}

static int splitAndSearch(const char *q, WxCityHit *out, int limit, bool *trunc)
{
    char buf[128];
    const char *segs[8];
    int n = wxcity_split_query(q, buf, sizeof(buf), segs, 8);
    if (n <= 0)
        return 0;
    return wxcity_search(segs, n, out, limit, trunc);
}

void test_split_basic(void)
{
    char buf[128];
    const char *segs[8];
    TEST_ASSERT_EQUAL_INT(1, wxcity_split_query("廊坊", buf, sizeof(buf), segs, 8));
    TEST_ASSERT_EQUAL_STRING("廊坊", segs[0]);
    TEST_ASSERT_EQUAL_INT(2, wxcity_split_query("河北 廊坊", buf, sizeof(buf), segs, 8));
    TEST_ASSERT_EQUAL_STRING("河北", segs[0]);
    TEST_ASSERT_EQUAL_STRING("廊坊", segs[1]);
    TEST_ASSERT_EQUAL_INT(2, wxcity_split_query("河北　廊坊", buf, sizeof(buf), segs, 8)); /* 全角空格 */
    TEST_ASSERT_EQUAL_INT(0, wxcity_split_query("langfang", buf, sizeof(buf), segs, 8)); /* 纯 ASCII */
    TEST_ASSERT_EQUAL_INT(0, wxcity_split_query("", buf, sizeof(buf), segs, 8));
    TEST_ASSERT_EQUAL_INT(1, wxcity_split_query("abc 廊坊", buf, sizeof(buf), segs, 8)); /* 混合：ASCII 段丢弃 */
}

void test_search_langfang_exact_first(void)
{
    WxCityHit out[10];
    bool trunc = false;
    int n = splitAndSearch("廊坊", out, 10, &trunc);
    TEST_ASSERT_TRUE(n >= 2);
    TEST_ASSERT_EQUAL_UINT32(101090601, out[0].code); /* 市名精确命中排首 */
    TEST_ASSERT_NOT_NULL(strstr(out[0].label, "河北"));
    TEST_ASSERT_NOT_NULL(strstr(out[0].label, "廊坊"));
}

void test_search_cross_level_and(void)
{
    WxCityHit out[10];
    bool trunc = false;
    int n = splitAndSearch("河北 廊坊", out, 10, &trunc); /* 跨级 AND */
    TEST_ASSERT_TRUE(n >= 2);
    bool hasSanhe = false;
    for (int i = 0; i < n; i++)
        if (strstr(out[i].label, "三河"))
            hasSanhe = true;
    TEST_ASSERT_TRUE(hasSanhe);
}

void test_search_county(void)
{
    WxCityHit out[10];
    bool trunc = false;
    int n = splitAndSearch("三河", out, 10, &trunc);
    TEST_ASSERT_EQUAL_INT(1, n);
    TEST_ASSERT_EQUAL_UINT32(101090609, out[0].code);
    TEST_ASSERT_NOT_NULL(strstr(out[0].label, "河北"));
}

void test_search_chaoyang_ambiguous(void)
{
    WxCityHit out[10];
    bool trunc = false;
    int n = splitAndSearch("朝阳", out, 10, &trunc);
    TEST_ASSERT_TRUE(n >= 2);
    /* 精确名优先：北京 朝阳区（县名精确）与辽宁朝阳市（市名精确）均在，
     * 省序北京在前（北京为表内首省） */
    TEST_ASSERT_NOT_NULL(strstr(out[0].label, "北京"));
}

void test_search_zhihaixia_label_norm(void)
{
    WxCityHit out[10];
    bool trunc = false;
    int n = splitAndSearch("济源", out, 10, &trunc);
    TEST_ASSERT_EQUAL_INT(1, n);
    TEST_ASSERT_EQUAL_UINT32(101181801, out[0].code);
    /* 归一："河南 济源 济源市"类重复段去掉，省段保留 */
    TEST_ASSERT_EQUAL_STRING("河南 济源 城区", out[0].label);
}

void test_search_truncated(void)
{
    WxCityHit out[5];
    bool trunc = false;
    int n = splitAndSearch("县", out, 5, &trunc); /* 大量"县"结尾台站 */
    TEST_ASSERT_EQUAL_INT(5, n);
    TEST_ASSERT_TRUE(trunc);
}

void test_search_ascii_and_empty(void)
{
    WxCityHit out[10];
    bool trunc = false;
    TEST_ASSERT_EQUAL_INT(0, splitAndSearch("langfang", out, 10, &trunc));
    TEST_ASSERT_EQUAL_INT(0, splitAndSearch("", out, 10, &trunc));
    TEST_ASSERT_FALSE(trunc);
}

void test_search_beijing_chaoyang(void)
{
    WxCityHit out[10];
    bool trunc = false;
    int n = splitAndSearch("北京 朝阳区", out, 10, &trunc);
    TEST_ASSERT_TRUE(n >= 1);
    TEST_ASSERT_EQUAL_UINT32(101010300, out[0].code);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_split_basic);
    RUN_TEST(test_search_langfang_exact_first);
    RUN_TEST(test_search_cross_level_and);
    RUN_TEST(test_search_county);
    RUN_TEST(test_search_chaoyang_ambiguous);
    RUN_TEST(test_search_zhihaixia_label_norm);
    RUN_TEST(test_search_truncated);
    RUN_TEST(test_search_ascii_and_empty);
    RUN_TEST(test_search_beijing_chaoyang);
    return UNITY_END();
}
