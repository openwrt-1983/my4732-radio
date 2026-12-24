/* 电台订阅简易格式转换纯逻辑单测（native + Unity；直接 include 头文件）
 * 覆盖：探测合取（BOM/前导空格/ConfigStore 反例）/ #分类 / 三段式剥离 /
 *       全角逗号 / 去重 / 300 台分片 / 9 类截断 / 超长裁剪。 */
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <unity.h>
#include "../../../../lib/RadioSub/RadioSubFmt.h"

void setUp(void) {}
void tearDown(void) {}

static char *OUT;

static bool conv(const char *in, RsfStat *st)
{
    OUT[0] = 0;
    return rsfSimpleToCfg(in, strlen(in), OUT, RSF_OUT_MAX, st);
}

void test_detect(void)
{
    TEST_ASSERT_TRUE(rsfIsSimpleTxt("#A\nx,http://a\n", 14));
    TEST_ASSERT_TRUE(rsfIsSimpleTxt("\xEF\xBB\xBF#A\nx,http://a\n", 17)); /* BOM */
    TEST_ASSERT_TRUE(rsfIsSimpleTxt("  #A\nx,http://a\n", 15));           /* 前导空格 */
    TEST_ASSERT_FALSE(rsfIsSimpleTxt("CATEGORY_NAME_0 = \"A\"\nCATEGORY_CONTENT_0_START\nx,http://a\nCATEGORY_CONTENT_0_END\n", 86));
    TEST_ASSERT_FALSE(rsfIsSimpleTxt("#A\nno url here\n", 16)); /* 无 ,http */
}

void test_basic_convert(void)
{
    const char *in = "#大猫电台\n大猫1台,http://a/1\n大猫2台,http://a/2,0\n#Asia\nAsiaFM,http://b/1\n";
    RsfStat st;
    TEST_ASSERT_TRUE(conv(in, &st));
    TEST_ASSERT_EQUAL_INT(2, st.cats);
    TEST_ASSERT_EQUAL_INT(3, st.stns);
    TEST_ASSERT_NOT_NULL(strstr(OUT, "CATEGORY_NAME_0"));
    TEST_ASSERT_NOT_NULL(strstr(OUT, "大猫1台,http://a/1\n"));
    TEST_ASSERT_NOT_NULL(strstr(OUT, "大猫2台,http://a/2\n")); /* 三段剥离 */
    TEST_ASSERT_NOT_NULL(strstr(OUT, "CATEGORY_CONTENT_1_START"));
    TEST_ASSERT_NOT_NULL(strstr(OUT, "AsiaFM,http://b/1"));
}

void test_fullwidth_and_space(void)
{
    const char *in = "#A\n  台1 ，http://a/1  \n";
    RsfStat st;
    TEST_ASSERT_TRUE(conv(in, &st));
    TEST_ASSERT_NOT_NULL(strstr(OUT, "台1,http://a/1\n"));
}

void test_dedup(void)
{
    const char *in = "#A\n台1,http://a/1\n台1,http://a/1\n台2,http://a/2\n";
    RsfStat st;
    TEST_ASSERT_TRUE(conv(in, &st));
    TEST_ASSERT_EQUAL_INT(2, st.stns);
    TEST_ASSERT_EQUAL_INT(1, st.dropped);
}

void test_split_300(void)
{
    char in[8192];
    strcpy(in, "#大列表\n");
    for (int i = 0; i < 300; i++)
    {
        char l[64];
        snprintf(l, sizeof(l), "台%d,http://a/%d\n", i, i);
        strcat(in, l);
    }
    RsfStat st;
    TEST_ASSERT_TRUE(conv(in, &st));
    TEST_ASSERT_EQUAL_INT(3, st.cats);
    TEST_ASSERT_EQUAL_INT(300, st.stns);
    TEST_ASSERT_NOT_NULL(strstr(OUT, "CATEGORY_NAME_0 = \"大列表\""));
    TEST_ASSERT_NOT_NULL(strstr(OUT, "CATEGORY_NAME_1 = \"大列表(2)\""));
    TEST_ASSERT_NOT_NULL(strstr(OUT, "CATEGORY_NAME_2 = \"大列表(3)\""));
}

void test_cat_cap_9(void)
{
    char in[2048];
    in[0] = 0;
    for (int c = 0; c < 9; c++)
    {
        char l[64];
        snprintf(l, sizeof(l), "#C%d\n台%d,http://a/%d\n", c, c, c);
        strcat(in, l);
    }
    RsfStat st;
    TEST_ASSERT_TRUE(conv(in, &st));
    TEST_ASSERT_EQUAL_INT(8, st.cats);
    TEST_ASSERT_EQUAL_INT(8, st.stns);
    TEST_ASSERT_EQUAL_INT(1, st.dropped);
}

void test_comma_url(void)
{
    /* URL 本身含逗号（尾部非纯数字）：保留 */
    const char *in = "#A\n台1,http://a/x,y\n";
    RsfStat st;
    TEST_ASSERT_TRUE(conv(in, &st));
    TEST_ASSERT_NOT_NULL(strstr(OUT, "http://a/x,y\n"));
}

void test_truncate_long(void)
{
    char in[512];
    char name[80];
    memset(name, 'a', 60);
    name[60] = 0;
    snprintf(in, sizeof(in), "#A\n%s,http://a/1\n", name);
    RsfStat st;
    TEST_ASSERT_TRUE(conv(in, &st));
    /* 名称被裁到 48B */
    TEST_ASSERT_NOT_NULL(strstr(OUT, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa,http"));
}

int main(int, char **)
{
    OUT = (char *)malloc(RSF_OUT_MAX);
    UNITY_BEGIN();
    RUN_TEST(test_detect);
    RUN_TEST(test_basic_convert);
    RUN_TEST(test_fullwidth_and_space);
    RUN_TEST(test_dedup);
    RUN_TEST(test_split_300);
    RUN_TEST(test_cat_cap_9);
    RUN_TEST(test_comma_url);
    RUN_TEST(test_truncate_long);
    int rc = UNITY_END();
    free(OUT);
    return rc;
}
