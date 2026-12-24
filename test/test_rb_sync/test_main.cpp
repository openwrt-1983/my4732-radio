/* 在线目录纯逻辑单元测试（native + Unity；直接 include RbSyncLogic.h）
 * 覆盖：UTF-8 码点截断（P1-7）/ 台名校验 / URL 校验。 */
#include <stdint.h>
#include <string.h>
#include <cstdio>
#include <unity.h>
#include "../../../../lib/RbSync/RbSyncLogic.h"

void setUp(void) {}
void tearDown(void) {}

void test_truncate_utf8_ascii(void)
{
    char buf[] = "hello";
    TEST_ASSERT_EQUAL_INT(5, rbTruncateUtf8(buf, 10));
    TEST_ASSERT_EQUAL_INT(3, rbTruncateUtf8(buf, 3));
}

void test_truncate_utf8_cjk_boundary(void)
{
    /* "中央广播"（字节转义防 MinGW 源码集差异）= 4 字 × 3B = 12B；cap=10 → 3 字（9B） */
    const char *s = "\xe4\xb8\xad\xe5\xa4\xae\xe5\xb9\xbf\xe6\x92\xad";
    TEST_ASSERT_EQUAL_INT(9, rbTruncateUtf8(s, 10));
    TEST_ASSERT_EQUAL_INT(12, rbTruncateUtf8(s, 12));
    TEST_ASSERT_EQUAL_INT(9, rbTruncateUtf8(s, 11)); /* 第 4 字越界回落 9（码点边界） */
}

/* 3 字节 CJK 占位字（"十"）重复构造 n 字台名（strlen 依赖源码字节，转义构造稳定） */
static const char *CJK3 = "\xe5\x8d\x81";
static char rep[80];
static const char *fillName(int nChars)
{
    rep[0] = '\0';
    for (int i = 0; i < nChars; i++)
        strcat(rep, CJK3);
    return rep;
}

void test_valid_name(void)
{
    int nb = 0;
    TEST_ASSERT_TRUE(rbValidName("Radio Test", &nb));
    TEST_ASSERT_EQUAL_INT(10, nb);
    TEST_ASSERT_TRUE(rbValidName("\xe4\xb8\xad\xe5\xa4\xae\xe5\xb9\xbf\xe6\x92\xad\xe7\x94\xb5\xe5\x8f\xb0", &nb)); /* 6 字 18B */
    TEST_ASSERT_EQUAL_INT(18, nb);
    TEST_ASSERT_FALSE(rbValidName("", &nb));
    TEST_ASSERT_FALSE(rbValidName(NULL, &nb));
    /* 16 字 = 48B 合法；17 字 = 51B 超限（CFG_NAME_MAX=48） */
    TEST_ASSERT_TRUE(rbValidName(fillName(16), &nb));
    TEST_ASSERT_EQUAL_INT(48, nb);
    {
        const char *s17 = fillName(17);
        /* 诊断值随断言消息暴露（Unity runner 吞 stdout）：trunc49 应为 48（截到 16 字） */
        int t49 = rbTruncateUtf8(s17, RB_NAME_MAX + 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(48, t49, "trunc49 of 17-char (51B) name");
        TEST_ASSERT_FALSE_MESSAGE(rbValidName(s17, &nb), "17 chars should exceed 48B");
    }
    /* 坏 UTF-8：单字节续字节开头 */
    TEST_ASSERT_FALSE(rbValidName("\x80\x81", &nb));
}

void test_valid_url(void)
{
    TEST_ASSERT_TRUE(rbValidUrl("http://example.com/stream"));
    TEST_ASSERT_TRUE(rbValidUrl("https://example.com/stream.mp3"));
    TEST_ASSERT_FALSE(rbValidUrl("ftp://example.com"));
    TEST_ASSERT_FALSE(rbValidUrl("example.com"));
    TEST_ASSERT_FALSE(rbValidUrl(""));
    /* 161 字节超限 */
    char big[200];
    memset(big, 'a', sizeof(big));
    memcpy(big, "http://", 7);
    big[199] = '\0';
    TEST_ASSERT_FALSE(rbValidUrl(big));
    big[159] = '\0';
    TEST_ASSERT_TRUE(rbValidUrl(big)); /* 159B 合法 */
}

/* ===== rbResolveDirUrl（附录 P v3 目录源解析） ===== */
void test_resolve_explicit(void) /* resolve: explicit（显式优先） */
{
    char out[112] = {0};
    TEST_ASSERT_EQUAL(2, rbResolveDirUrl("http://d.example/x", "http://ota.example", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("http://d.example/x", out);
}
void test_resolve_follow(void) /* resolve: follow（空 dirurl 回落 OTA） */
{
    char out[112] = {0};
    TEST_ASSERT_EQUAL(1, rbResolveDirUrl("", "http://ota.example", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("http://ota.example", out);
    TEST_ASSERT_EQUAL(1, rbResolveDirUrl(NULL, "http://ota.example", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("http://ota.example", out);
}
void test_resolve_none(void) /* resolve: none（双空=无源） */
{
    char out[112] = {0};
    TEST_ASSERT_EQUAL(0, rbResolveDirUrl("", "", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("", out);
    TEST_ASSERT_EQUAL(0, rbResolveDirUrl(NULL, NULL, out, sizeof(out)));
}
void test_resolve_cap(void) /* resolve: cap（超长裁剪不断言内容，只断不越界+源码正确） */
{
    char out[8] = {0};
    TEST_ASSERT_EQUAL(2, rbResolveDirUrl("http://very.long.example/path", NULL, out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("http://", out); /* cap-1 截断 */
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_truncate_utf8_ascii);
    RUN_TEST(test_truncate_utf8_cjk_boundary);
    RUN_TEST(test_valid_name);
    RUN_TEST(test_valid_url);
    RUN_TEST(test_resolve_explicit);
    RUN_TEST(test_resolve_follow);
    RUN_TEST(test_resolve_none);
    RUN_TEST(test_resolve_cap);
    return UNITY_END();
}
