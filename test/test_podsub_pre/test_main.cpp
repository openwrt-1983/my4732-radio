/* 预解析清单文本行解析纯逻辑单元测试（native + Unity；直接 include 头文件）
 * 覆盖：行分类（magic/#F/E/忽略）+ magic 版本校验 + #F 标题解析（trim/截断/
 *       制表符防御）+ E 行解析（三列/两列/缺列/URL 校验/UTF-8 截断/时长溢出）+
 *       BOM/CR 处理在读取器侧（设备端 PodSub.cpp，此处测行级契约）。 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unity.h>
#include "../../../../lib/PodSub/PodSubPreLogic.h"

void setUp(void) {}
void tearDown(void) {}

void test_classify(void)
{
    TEST_ASSERT_EQUAL(POD_PRE_LINE_MAGIC, podpreClassify("#PODPREP 1"));
    TEST_ASSERT_EQUAL(POD_PRE_LINE_MAGIC, podpreClassify("#PODPREP"));
    TEST_ASSERT_EQUAL(POD_PRE_LINE_FEED, podpreClassify("#F 三体广播剧"));
    TEST_ASSERT_EQUAL(POD_PRE_LINE_FEED, podpreClassify("#F"));
    TEST_ASSERT_EQUAL(POD_PRE_LINE_EP, podpreClassify("E http://a.com/1.mp3\t第一集\t60"));
    TEST_ASSERT_EQUAL(POD_PRE_LINE_EP, podpreClassify("E\thttp://a.com/1.mp3\t第一集"));
    TEST_ASSERT_EQUAL(POD_PRE_LINE_IGNORE, podpreClassify(""));
    TEST_ASSERT_EQUAL(POD_PRE_LINE_IGNORE, podpreClassify("#comment"));
    TEST_ASSERT_EQUAL(POD_PRE_LINE_IGNORE, podpreClassify("#FX"));      /* 非 #F+空格 */
    TEST_ASSERT_EQUAL(POD_PRE_LINE_IGNORE, podpreClassify("EX"));       /* 非 E+空格 */
    TEST_ASSERT_EQUAL(POD_PRE_LINE_IGNORE, podpreClassify("e http://a.com/x.mp3\tt")); /* 小写 */
    TEST_ASSERT_EQUAL(POD_PRE_LINE_IGNORE, podpreClassify(NULL));
}

void test_magic(void)
{
    TEST_ASSERT_TRUE(podpreMagicOk("#PODPREP 1"));
    TEST_ASSERT_FALSE(podpreMagicOk("#PODPREP 2"));   /* 版本不符 */
    TEST_ASSERT_FALSE(podpreMagicOk("#PODPREP"));     /* 缺版本 */
    TEST_ASSERT_FALSE(podpreMagicOk("#PODPREP 1x"));  /* 尾部残留 */
    TEST_ASSERT_FALSE(podpreMagicOk("#PODPREP x"));
    TEST_ASSERT_FALSE(podpreMagicOk("#F xxx"));
    TEST_ASSERT_FALSE(podpreMagicOk(NULL));
}

void test_parse_feed(void)
{
    char t[64];
    TEST_ASSERT_TRUE(podpreParseFeed("#F 三体广播剧", t, sizeof(t)));
    TEST_ASSERT_EQUAL_STRING("三体广播剧", t);
    TEST_ASSERT_TRUE(podpreParseFeed("#F", t, sizeof(t))); /* 空标题合法 */
    TEST_ASSERT_EQUAL_STRING("", t);
    TEST_ASSERT_TRUE(podpreParseFeed("#F   前后空白  ", t, sizeof(t)));
    TEST_ASSERT_EQUAL_STRING("前后空白", t);
    TEST_ASSERT_TRUE(podpreParseFeed("#F a\tb", t, sizeof(t))); /* 制表符防御截断 */
    TEST_ASSERT_EQUAL_STRING("a", t);
    /* 超长截断：100 汉字 ×3B = 300B > cap-1 → UTF-8 边界截断 */
    char big[400];
    memset(big, 0, sizeof(big));
    for (int i = 0; i < 100; i++) strcat(big, "汉");
    char line[400];
    /* cap=11 → n=10 边界落在「汉」第 2 字节（续字节）→ 回退到 9（3 整字） */
    char small[11];
    snprintf(line, sizeof(line), "#F %s", big);
    TEST_ASSERT_TRUE(podpreParseFeed(line, small, sizeof(small)));
    TEST_ASSERT_EQUAL_UINT32(9u, (unsigned)strlen(small)); /* 3 汉字 ×3B，续字节回退 */
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned)(strlen(small) % 3));
    /* cap=10 → n=9 边界恰为整字起点 → 直接保留 9 */
    char small2[10];
    TEST_ASSERT_TRUE(podpreParseFeed(line, small2, sizeof(small2)));
    TEST_ASSERT_EQUAL_UINT32(9u, (unsigned)strlen(small2));
    TEST_ASSERT_FALSE(podpreParseFeed("E http://a.com/x.mp3\tt", t, sizeof(t)));
    TEST_ASSERT_FALSE(podpreParseFeed(NULL, t, sizeof(t)));
}

void test_parse_ep_ok(void)
{
    char url[512], title[96];
    uint32_t dur = 99;
    TEST_ASSERT_TRUE(podpreParseEp("E http://a.com/1.mp3\t第一集 科学边界\t3600", url, sizeof(url), title, sizeof(title), &dur));
    TEST_ASSERT_EQUAL_STRING("http://a.com/1.mp3", url);
    TEST_ASSERT_EQUAL_STRING("第一集 科学边界", title);
    TEST_ASSERT_EQUAL_UINT32(3600u, dur);

    dur = 0;
    TEST_ASSERT_TRUE(podpreParseEp("E https://a.com/2.m4a\t第二集", url, sizeof(url), title, sizeof(title), &dur));
    TEST_ASSERT_EQUAL_STRING("https://a.com/2.m4a", url);
    TEST_ASSERT_EQUAL_STRING("第二集", title);
    TEST_ASSERT_EQUAL_UINT32(0u, dur); /* 缺省时长 */
}

void test_parse_ep_negative(void)
{
    char url[64], title[96];
    uint32_t dur = 7;
    /* 无制表符 */
    TEST_ASSERT_FALSE(podpreParseEp("E http://a.com/1.mp3", url, sizeof(url), title, sizeof(title), &dur));
    /* URL 非 http */
    TEST_ASSERT_FALSE(podpreParseEp("E ftp://a.com/1.mp3\tt", url, sizeof(url), title, sizeof(title), &dur));
    /* URL 空 */
    TEST_ASSERT_FALSE(podpreParseEp("E \ttitle", url, sizeof(url), title, sizeof(title), &dur));
    /* 标题空 */
    TEST_ASSERT_FALSE(podpreParseEp("E http://a.com/1.mp3\t", url, sizeof(url), title, sizeof(title), &dur));
    /* URL 含空格（不可见 ASCII 规则外） */
    TEST_ASSERT_FALSE(podpreParseEp("E http://a.com/1 .mp3\tt", url, sizeof(url), title, sizeof(title), &dur));
    /* 时长非数字 */
    TEST_ASSERT_FALSE(podpreParseEp("E http://a.com/1.mp3\tt\tabc", url, sizeof(url), title, sizeof(title), &dur));
    TEST_ASSERT_EQUAL_UINT32(0u, dur); /* 失败时出参清零（头文件约定：进入即清零） */
    /* 非 E 行 */
    TEST_ASSERT_FALSE(podpreParseEp("#F x", url, sizeof(url), title, sizeof(title), &dur));
    TEST_ASSERT_FALSE(podpreParseEp(NULL, url, sizeof(url), title, sizeof(title), &dur));
}

void test_parse_ep_duration_overflow(void)
{
    char url[64], title[96];
    uint32_t dur = 0;
    TEST_ASSERT_TRUE(podpreParseEp("E http://a.com/1.mp3\tt\t99999999999", url, sizeof(url), title, sizeof(title), &dur));
    TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFFu, dur);
    TEST_ASSERT_TRUE(podpreParseEp("E http://a.com/1.mp3\tt\t 42 ", url, sizeof(url), title, sizeof(title), &dur));
    TEST_ASSERT_EQUAL_UINT32(42u, dur); /* 前导空白容忍 */
}

void test_parse_ep_title_utf8_clip(void)
{
    char url[64], title[16];
    /* 60「集」×3B=180B 标题 → cap=16 截 15B（边界恰为整字起点） */
    char line[512];
    char big[512] = {0};
    for (int i = 0; i < 60; i++) strcat(big, "集");
    snprintf(line, sizeof(line), "E http://a.com/1.mp3\t%s\t10", big);
    TEST_ASSERT_TRUE(podpreParseEp(line, url, sizeof(url), title, sizeof(title), NULL));
    TEST_ASSERT_EQUAL_UINT32(15u, (unsigned)strlen(title)); /* 5 汉字 ×3B */
    TEST_ASSERT_EQUAL_UINT32(0u, (unsigned)(strlen(title) % 3));
}

void test_url_ok(void)
{
    TEST_ASSERT_TRUE(podpreUrlOk("http://a.com/x.mp3", 64));
    TEST_ASSERT_TRUE(podpreUrlOk("https://a.com:8443/dav/x.m4a", 64));
    TEST_ASSERT_FALSE(podpreUrlOk("", 64));
    TEST_ASSERT_FALSE(podpreUrlOk("http://a.com/x.mp3", 8));  /* 容量不足 */
    TEST_ASSERT_FALSE(podpreUrlOk("HTTP://a.com/x.mp3", 64)); /* 大写协议 */
    TEST_ASSERT_FALSE(podpreUrlOk("//a.com/x.mp3", 64));
    TEST_ASSERT_FALSE(podpreUrlOk("http://a.com/\x01", 64));  /* 控制字符 */
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_classify);
    RUN_TEST(test_magic);
    RUN_TEST(test_parse_feed);
    RUN_TEST(test_parse_ep_ok);
    RUN_TEST(test_parse_ep_negative);
    RUN_TEST(test_parse_ep_duration_overflow);
    RUN_TEST(test_parse_ep_title_utf8_clip);
    RUN_TEST(test_url_ok);
    return UNITY_END();
}
