/**
 * @file test_main.cpp
 * @brief WiFi 配网纯逻辑单元测试（native + Unity；docs/WiFi配网方案.md §11.1）
 *
 * 覆盖：QR 载荷转义（;,:\"\\ 与中文 SSID）、热点名生成、8 位数字密码生成、
 * /api/save 入参校验、断连原因文案映射。
 * 运行：pio test -e native -f test_wifiprovlogic
 */
#include <string.h>
#include <unity.h>
#include "../../../../lib/WifiProv/WifiProvLogic.h"

void setUp(void) {}
void tearDown(void) {}

/* ---- 基础载荷（v1.1 热点无密码 → nopass 分支） ---- */
void test_qr_basic(void)
{
    char buf[WPROV_QR_CAP];
    size_t n = wprovBuildQrPayload("My4732Radio-A1B2", "", buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("WIFI:T:nopass;S:My4732Radio-A1B2;;", buf);
    TEST_ASSERT_EQUAL_INT(34, n);
}

/* ---- 特殊字符转义：\ ; , : " 前缀反斜杠（SSID 与 WPA 分支密码两路都验） ---- */
void test_qr_escape(void)
{
    char buf[WPROV_QR_CAP];
    wprovBuildQrPayload("a;b,c:d\"e\\f", "", buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("WIFI:T:nopass;S:a\\;b\\,c\\:d\\\"e\\\\f;;", buf);
    wprovBuildQrPayload("ap", "1;2", buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("WIFI:T:WPA;S:ap;P:1\\;2;;", buf);
}

/* ---- 中文 SSID（UTF-8 字节直通，非特殊字符不转义） ---- */
void test_qr_utf8(void)
{
    char buf[WPROV_QR_CAP];
    wprovBuildQrPayload("中文热点", "12345678", buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("WIFI:T:WPA;S:中文热点;P:12345678;;", buf);
}

/* ---- 最坏容量：32B 全特殊字符 SSID + 63B 全特殊密码不越界 ---- */
void test_qr_worst_case(void)
{
    char ssid[33], pass[64], buf[WPROV_QR_CAP];
    memset(ssid, ';', 32); ssid[32] = 0;
    memset(pass, ':', 63); pass[63] = 0;
    size_t n = wprovBuildQrPayload(ssid, pass, buf, sizeof(buf));
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_TRUE(strncmp(buf, "WIFI:T:WPA;S:", 13) == 0);
    TEST_ASSERT_TRUE(strlen(buf) == n);
    TEST_ASSERT_TRUE(n <= WPROV_QR_CAP - 1);
}

/* ---- 热点名 ---- */
void test_ap_name(void)
{
    char name[33];
    wprovMakeApName("A1B2", name, sizeof(name));
    TEST_ASSERT_EQUAL_STRING("My4732Radio-A1B2", name);
    wprovMakeApName(NULL, name, sizeof(name));
    TEST_ASSERT_EQUAL_STRING("My4732Radio-0000", name);
}

/* ---- 8 位数字密码生成已随热点开放取消（v1.1）；validate 覆盖目标网密码 ---- */

/* ---- /api/save 入参校验 ---- */
void test_validate(void)
{
    TEST_ASSERT_EQUAL_INT(0, wprovValidateCreds("home", "12345678"));
    TEST_ASSERT_EQUAL_INT(0, wprovValidateCreds("opennet", "")); /* 开放网络：空密码合法 */
    char s[34], p[64];
    memset(s, 'a', 33); s[33] = 0;
    TEST_ASSERT_EQUAL_INT(1, wprovValidateCreds(s, "12345678")); /* SSID 33B 超限 */
    TEST_ASSERT_EQUAL_INT(1, wprovValidateCreds("", "12345678"));
    TEST_ASSERT_EQUAL_INT(1, wprovValidateCreds(NULL, "12345678"));
    TEST_ASSERT_EQUAL_INT(2, wprovValidateCreds("home", "1234567"));  /* 7B */
    TEST_ASSERT_EQUAL_INT(2, wprovValidateCreds("home", "123456712345671234567123456712345671234567123456712345671234567x")); /* 64B */
    memset(p, 'a', 63); p[63] = 0;
    TEST_ASSERT_EQUAL_INT(0, wprovValidateCreds("home", p)); /* 63B 边界合法 */
}

/* ---- 断连原因文案 ---- */
void test_err_reason(void)
{
    TEST_ASSERT_EQUAL_STRING("密码错误或鉴权失败", wprovErrFromReason(2));
    TEST_ASSERT_EQUAL_STRING("密码错误或鉴权失败", wprovErrFromReason(201 + 1)); /* 202 */
    TEST_ASSERT_EQUAL_STRING("找不到该网络", wprovErrFromReason(201));
    TEST_ASSERT_EQUAL_STRING("连接失败，请重试", wprovErrFromReason(0));
    TEST_ASSERT_EQUAL_STRING("连接失败，请重试", wprovErrFromReason(99));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_qr_basic);
    RUN_TEST(test_qr_escape);
    RUN_TEST(test_qr_utf8);
    RUN_TEST(test_qr_worst_case);
    RUN_TEST(test_ap_name);
    RUN_TEST(test_validate);
    RUN_TEST(test_err_reason);
    return UNITY_END();
}
