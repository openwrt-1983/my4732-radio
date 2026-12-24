/**
 * @file test_main.cpp
 * @brief OtaVersion + OtaUrl 纯函数单元测试（docs/OTA与心跳上报方案.md 附录 P.3/P.5）
 *
 * ota_url_* 用例与 sim/portal/check.js 的 JS 版 otaUrlClean 同名对齐（grep 审计两端：
 * ota_url: 前缀用例名必须成对出现）。
 */
#include <unity.h>
#include "OtaVersion.h"
#include "OtaUrl.h"
#include "OtaNotes.h"
#include <string.h>

void setUp(void) {}
void tearDown(void) {}

static void assert_parse(const char *s, uint8_t M, uint8_t m, uint8_t p, bool ok)
{
    OtaVersion v = {9, 9, 9};
    TEST_ASSERT_EQUAL_MESSAGE(ok, otaVersionParse(s, &v), s);
    if (ok)
    {
        TEST_ASSERT_EQUAL_UINT8(M, v.major);
        TEST_ASSERT_EQUAL_UINT8(m, v.minor);
        TEST_ASSERT_EQUAL_UINT8(p, v.patch);
    }
    else
    {
        TEST_ASSERT_EQUAL_UINT8(0, v.major);
        TEST_ASSERT_EQUAL_UINT8(0, v.minor);
        TEST_ASSERT_EQUAL_UINT8(0, v.patch);
    }
}

void test_parse_valid(void)
{
    assert_parse("2.21.0", 2, 21, 0, true);
    assert_parse("0.0.0", 0, 0, 0, true);
    assert_parse("10.3.255", 10, 3, 255, true);
    assert_parse("1.2.3", 1, 2, 3, true);
}

void test_parse_invalid(void)
{
    assert_parse("", 0, 0, 0, false);
    assert_parse("2.21", 0, 0, 0, false);   /* 缺段 */
    assert_parse("2.21.0.1", 0, 0, 0, false); /* 多段 */
    assert_parse("v2.21.0", 0, 0, 0, false);  /* 前缀字符 */
    assert_parse("2.x.0", 0, 0, 0, false);    /* 非数字 */
    assert_parse("256.0.0", 0, 0, 0, false);  /* 段溢出 uint8 */
    assert_parse("2.-1.0", 0, 0, 0, false);   /* 负号 */
    assert_parse(" 2.21.0", 0, 0, 0, false);  /* 前导空白 */
}

void test_parse_null_safe(void)
{
    OtaVersion v = {1, 1, 1};
    TEST_ASSERT_FALSE(otaVersionParse(NULL, &v));
    TEST_ASSERT_EQUAL_UINT8(0, v.major);
    TEST_ASSERT_FALSE(otaVersionParse("1.2.3", NULL));
}

void test_compare(void)
{
    OtaVersion a = {2, 21, 0}, b = {2, 21, 1}, c = {2, 20, 9}, d = {3, 0, 0};
    TEST_ASSERT_EQUAL(0, otaVersionCompare(&a, &a));
    TEST_ASSERT_TRUE(otaVersionCompare(&b, &a) > 0);
    TEST_ASSERT_TRUE(otaVersionCompare(&a, &c) > 0); /* 次段权重高于补丁段 */
    TEST_ASSERT_TRUE(otaVersionCompare(&d, &a) > 0); /* 主段权重最高 */
    TEST_ASSERT_TRUE(otaVersionCompare(&a, &d) < 0);
}

void test_newer(void)
{
    TEST_ASSERT_TRUE(otaVersionNewer("2.21.1", "2.21.0"));
    TEST_ASSERT_TRUE(otaVersionNewer("2.22.0", "2.21.9"));
    TEST_ASSERT_FALSE(otaVersionNewer("2.21.0", "2.21.0")); /* 相等不升级 */
    TEST_ASSERT_FALSE(otaVersionNewer("2.20.9", "2.21.0")); /* 旧版不升级 */
    TEST_ASSERT_FALSE(otaVersionNewer("garbage", "2.21.0")); /* 非法远端不升级 */
    TEST_ASSERT_FALSE(otaVersionNewer("2.21.1", ""));        /* 非法本端不升级 */
    TEST_ASSERT_FALSE(otaVersionNewer(NULL, NULL));
}

/* ===== OtaUrl：与 check.js ota_url_* 同名 17 条（附录 P.3 规则表顺序） ===== */
static void url_case(const char *in, int wantReason, const char *wantOut)
{
    char out[128] = {0};
    int r = -1;
    bool ok = otaUrlValidate(in, out, sizeof(out), &r);
    TEST_ASSERT_EQUAL_MESSAGE(wantReason, r, in);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(wantOut, out, in);
    TEST_ASSERT_TRUE_MESSAGE(ok, in); /* 本表只列合法/清除/警告三态 */
}

void test_ota_url_valid(void) /* ota_url: valid */
{
    url_case("http://192.168.30.100:20001/my4732radio", OTA_URL_OK,
             "http://192.168.30.100:20001/my4732radio");
    url_case("https://ieomkg.myds.me:20001/proj", OTA_URL_OK,
             "https://ieomkg.myds.me:20001/proj");
}

void test_ota_url_clear(void) /* ota_url: clear（trim 后空=清除语义） */
{
    url_case("", OTA_URL_OK_CLEAR, "");
    url_case("   ", OTA_URL_OK_CLEAR, "");
    url_case("\t\t", OTA_URL_OK_CLEAR, "");
}

void test_ota_url_trim(void) /* ota_url: trim（前后空格/制表符剥除，正文保留） */
{
    url_case("  http://a.b  ", OTA_URL_OK, "http://a.b");
    url_case("\thttp://a.b\t", OTA_URL_OK, "http://a.b");
}

void test_ota_url_no_scheme(void) /* ota_url: no-scheme（缺协议/ftp/仅协议头残形） */
{
    char out[128];
    int r;
    TEST_ASSERT_FALSE(otaUrlValidate("192.168.1.1", out, sizeof(out), &r));
    TEST_ASSERT_EQUAL(OTA_URL_ERR_PREFIX, r);
    TEST_ASSERT_FALSE(otaUrlValidate("ftp://x", out, sizeof(out), &r));
    TEST_ASSERT_EQUAL(OTA_URL_ERR_PREFIX, r);
    TEST_ASSERT_FALSE(otaUrlValidate("http:/x", out, sizeof(out), &r)); /* 单斜杠 */
    TEST_ASSERT_EQUAL(OTA_URL_ERR_PREFIX, r);
    TEST_ASSERT_FALSE(otaUrlValidate("http:///x", out, sizeof(out), &r)); /* 三斜杠 */
    TEST_ASSERT_EQUAL(OTA_URL_ERR_PREFIX, r);
}

void test_ota_url_uppercase_scheme(void) /* ota_url: uppercase-scheme（严格小写，不归一化） */
{
    char out[128];
    int r;
    TEST_ASSERT_FALSE(otaUrlValidate("HTTP://x", out, sizeof(out), &r));
    TEST_ASSERT_EQUAL(OTA_URL_ERR_PREFIX, r);
    TEST_ASSERT_FALSE(otaUrlValidate("Https://x", out, sizeof(out), &r));
    TEST_ASSERT_EQUAL(OTA_URL_ERR_PREFIX, r);
}

void test_ota_url_bad_chars(void) /* ota_url: bad-chars（空白/全角空格/NBSP/中文/控制符） */
{
    char out[128];
    int r;
    TEST_ASSERT_FALSE(otaUrlValidate("http://a b", out, sizeof(out), &r)); /* 内部空格 */
    TEST_ASSERT_EQUAL(OTA_URL_ERR_CHARS, r);
    TEST_ASSERT_FALSE(otaUrlValidate("http://a\tb", out, sizeof(out), &r)); /* 内部 tab */
    TEST_ASSERT_EQUAL(OTA_URL_ERR_CHARS, r);
    TEST_ASSERT_FALSE(otaUrlValidate("http://a\xe3\x80\x80b", out, sizeof(out), &r)); /* U+3000 */
    TEST_ASSERT_EQUAL(OTA_URL_ERR_CHARS, r);
    TEST_ASSERT_FALSE(otaUrlValidate("http://a\xc2\xa0b", out, sizeof(out), &r)); /* NBSP */
    TEST_ASSERT_EQUAL(OTA_URL_ERR_CHARS, r);
    TEST_ASSERT_FALSE(otaUrlValidate("http://\xe4\xb8\xad.b", out, sizeof(out), &r)); /* 中文 */
    TEST_ASSERT_EQUAL(OTA_URL_ERR_CHARS, r);
    TEST_ASSERT_FALSE(otaUrlValidate("http://a\x01b", out, sizeof(out), &r)); /* 控制符 */
    TEST_ASSERT_EQUAL(OTA_URL_ERR_CHARS, r);
}

void test_ota_url_len_boundary(void) /* ota_url: len-boundary（96/97 字节） */
{
    char out[128];
    int r;
    /* 96 字节合法：https:// (8) + 88 */
    char ok[128] = "https://";
    strcat(ok, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"); /* 88 a */
    TEST_ASSERT_EQUAL_INT(96, (int)strlen(ok));
    TEST_ASSERT_TRUE(otaUrlValidate(ok, out, sizeof(out), &r));
    TEST_ASSERT_EQUAL(OTA_URL_OK, r);
    /* 97 字节拒绝 */
    char bad[128];
    strcpy(bad, ok);
    strcat(bad, "a");
    TEST_ASSERT_FALSE(otaUrlValidate(bad, out, sizeof(out), &r));
    TEST_ASSERT_EQUAL(OTA_URL_ERR_LEN, r);
}

void test_ota_url_trailing_slash_warn(void) /* ota_url: trailing-slash（warn 不强改） */
{
    url_case("http://a.b/", OTA_URL_OK_WARN, "http://a.b/");
}

/* ===== otaNotesSplit（附录 R v2；与 JS/平台字符串形态同源） ===== */
void test_notes_basic(void) /* notes: basic（多行拆分+trim） */
{
    char out[OTA_NOTES_MAX][OTA_NOTE_MAX + 1];
    uint8_t n = otaNotesSplit("新增更新内容弹窗\n修复下载卡 0%\n目录源可独立配置", out, OTA_NOTES_MAX);
    TEST_ASSERT_EQUAL(3, n);
    TEST_ASSERT_EQUAL_STRING("新增更新内容弹窗", out[0]);
    TEST_ASSERT_EQUAL_STRING("修复下载卡 0%", out[1]);
    TEST_ASSERT_EQUAL_STRING("目录源可独立配置", out[2]);
}
void test_notes_crlf_empty(void) /* notes: crlf-empty（\r\n 与空行/全空） */
{
    char out[OTA_NOTES_MAX][OTA_NOTE_MAX + 1];
    TEST_ASSERT_EQUAL(2, otaNotesSplit("第一行\r\n第二行", out, OTA_NOTES_MAX));
    TEST_ASSERT_EQUAL_STRING("第一行", out[0]);
    TEST_ASSERT_EQUAL(0, otaNotesSplit("", out, OTA_NOTES_MAX));
    TEST_ASSERT_EQUAL(0, otaNotesSplit("\n\n \t \n", out, OTA_NOTES_MAX));
}
void test_notes_48b_boundary(void) /* notes: 48b-boundary（16 汉字=48B 满格 / 17 字劈字回退） */
{
    char out[OTA_NOTES_MAX][OTA_NOTE_MAX + 1];
    /* 16 汉字 ×3B = 48B 正好满格 */
    char full[64];
    strcpy(full, "一二三四五六七八九十一二三四五六");
    TEST_ASSERT_EQUAL_INT(48, (int)strlen(full));
    TEST_ASSERT_EQUAL(1, otaNotesSplit(full, out, OTA_NOTES_MAX));
    TEST_ASSERT_EQUAL_INT(48, (int)strlen(out[0]));
    /* 17 汉字：第 51 字节劈在多字节中间 → 回退到 48B 前导边界（16 字） */
    char over[64];
    strcpy(over, full);
    strcat(over, "七");
    TEST_ASSERT_EQUAL(1, otaNotesSplit(over, out, OTA_NOTES_MAX));
    TEST_ASSERT_EQUAL_INT(48, (int)strlen(out[0]));
}
void test_notes_ctl_chars(void) /* notes: ctl（控制字符/tab→空格） */
{
    char out[OTA_NOTES_MAX][OTA_NOTE_MAX + 1];
    otaNotesSplit("a\tb", out, OTA_NOTES_MAX);
    TEST_ASSERT_EQUAL_STRING("a b", out[0]);
}
void test_notes_cap6(void) /* notes: cap（超 6 条忽略） */
{
    char out[OTA_NOTES_MAX][OTA_NOTE_MAX + 1];
    TEST_ASSERT_EQUAL(6, otaNotesSplit("1\n2\n3\n4\n5\n6\n7\n8", out, 6));
    TEST_ASSERT_EQUAL_STRING("6", out[5]);
}
void test_notes_null(void) /* notes: null */
{
    char out[OTA_NOTES_MAX][OTA_NOTE_MAX + 1];
    TEST_ASSERT_EQUAL(0, otaNotesSplit(NULL, out, OTA_NOTES_MAX));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_parse_valid);
    RUN_TEST(test_parse_invalid);
    RUN_TEST(test_parse_null_safe);
    RUN_TEST(test_compare);
    RUN_TEST(test_newer);
    RUN_TEST(test_ota_url_valid);
    RUN_TEST(test_ota_url_clear);
    RUN_TEST(test_ota_url_trim);
    RUN_TEST(test_ota_url_no_scheme);
    RUN_TEST(test_ota_url_uppercase_scheme);
    RUN_TEST(test_ota_url_bad_chars);
    RUN_TEST(test_ota_url_len_boundary);
    RUN_TEST(test_ota_url_trailing_slash_warn);
    RUN_TEST(test_notes_basic);
    RUN_TEST(test_notes_crlf_empty);
    RUN_TEST(test_notes_48b_boundary);
    RUN_TEST(test_notes_ctl_chars);
    RUN_TEST(test_notes_cap6);
    RUN_TEST(test_notes_null);
    return UNITY_END();
}
