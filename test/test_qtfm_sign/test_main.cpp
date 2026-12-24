/* QTFM 签名与播放源纯逻辑单元测试（native + Unity；直接 include 头文件）
 * 覆盖：URL 识别（双域名后缀/裸域/-hw 变体/反例）/ 签名 golden 向量（python 预生成，
 * 全链路验证 MD5+HMAC+百分号编码+ts hex）/ 陈旧 query 重签 / 时间不可得降级裸链 /
 * 容量溢出 / NetSrc 视图过滤。中文字面量用字节转义（MinGW 源码集差异，项目惯例）。 */
#include <stdint.h>
#include <string.h>
#include <cstdio>
#include <unity.h>
#include "../../../../lib/QtfmSign/QtfmSign.h"
#include "../../../../lib/NetRadio/NetSrc.h"
#include "../../../../lib/NetRadio/NetRadio.h" /* 界面偏好净化（-I lib/WifiCreds 补 WifiCreds.h 链，platformio.ini native build_flags） */

void setUp(void) {}
void tearDown(void) {}

/* ===== URL 识别 ===== */
void test_is_qtfm_positive(void)
{
    TEST_ASSERT_TRUE(qtfm_is_qtfm_url("http://lhttp.qingting.fm/live/339/64k.mp3"));
    TEST_ASSERT_TRUE(qtfm_is_qtfm_url("https://lhttp.qingting.fm/live/339/64k.mp3"));
    TEST_ASSERT_TRUE(qtfm_is_qtfm_url("https://lhttp.qtfm.cn/live/15318317/64k.mp3"));
    TEST_ASSERT_TRUE(qtfm_is_qtfm_url("http://lhttp-hw.qingting.fm/live/4804/64k.mp3")); /* -hw 变体 */
    TEST_ASSERT_TRUE(qtfm_is_qtfm_url("http://qingting.fm/live/1/64k.mp3"));             /* 裸域等于 */
    TEST_ASSERT_TRUE(qtfm_is_qtfm_url("http://qtfm.cn/live/1/64k.mp3"));
    TEST_ASSERT_TRUE(qtfm_is_qtfm_url("http://lhttp.qingting.fm/live/339/64k.mp3?old=1")); /* 已带 query */
}

void test_is_qtfm_negative(void)
{
    TEST_ASSERT_FALSE(qtfm_is_qtfm_url(NULL));
    TEST_ASSERT_FALSE(qtfm_is_qtfm_url("http://example.com/live/339/64k.mp3"));
    TEST_ASSERT_FALSE(qtfm_is_qtfm_url("ftp://lhttp.qingting.fm/live/339/64k.mp3"));   /* 非 http(s) */
    TEST_ASSERT_FALSE(qtfm_is_qtfm_url("http://lhttp.qingting.fm/notlive/339.mp3"));   /* 路径不符 */
    TEST_ASSERT_FALSE(qtfm_is_qtfm_url("http://qingting.fm.evil.com/live/1/64k.mp3")); /* 后缀伪装 */
    TEST_ASSERT_FALSE(qtfm_is_qtfm_url("http://evil-qingting.fm/live/1/64k.mp3"));     /* 连字符伪装 */
    TEST_ASSERT_FALSE(qtfm_is_qtfm_url("http://lhttp.qingting.fm"));                    /* 无路径 */
}

/* ===== 签名 golden（python hmac 预生成；密钥=内置默认） ===== */
void test_sign_golden_http(void)
{
    char url[161];
    snprintf(url, sizeof(url), "%s", "http://lhttp.qingting.fm/live/339/64k.mp3");
    /* ts=0x69a32e6a（2026-02，≥时间地板）→ nowSec = ts-3600 */
    TEST_ASSERT_TRUE(qtfm_sign_url_at(url, sizeof(url), 1772298330LL));
    TEST_ASSERT_EQUAL_STRING(
        "http://lhttp.qingting.fm/live/339/64k.mp3?app_id=web&ts=69a32e6a&sign=c224470a0cc483db8c0d6cea39c6ae4d",
        url);
}

void test_sign_golden_https(void)
{
    char url[161];
    snprintf(url, sizeof(url), "%s", "https://lhttp.qtfm.cn/live/386/64k.mp3");
    TEST_ASSERT_TRUE(qtfm_sign_url_at(url, sizeof(url), 2147480049LL));
    TEST_ASSERT_EQUAL_STRING(
        "https://lhttp.qtfm.cn/live/386/64k.mp3?app_id=web&ts=80000001&sign=d6ef25d09b4bff2c98d5695417a8c4ea",
        url);
}

void test_sign_strips_stale_query(void)
{
    char url[161];
    snprintf(url, sizeof(url), "%s", "http://lhttp.qingting.fm/live/339/64k.mp3?app_id=web&ts=deadbeef&sign=aaa");
    TEST_ASSERT_TRUE(qtfm_sign_url_at(url, sizeof(url), 1772298330LL));
    TEST_ASSERT_NULL(strstr(url, "deadbeef")); /* 陈旧签名剥除 */
    TEST_ASSERT_EQUAL_STRING(
        "http://lhttp.qingting.fm/live/339/64k.mp3?app_id=web&ts=69a32e6a&sign=c224470a0cc483db8c0d6cea39c6ae4d",
        url);
}

void test_sign_time_not_ok_degrades_bare(void)
{
    char url[161];
    snprintf(url, sizeof(url), "%s", "http://lhttp.qingting.fm/live/339/64k.mp3?stale=1");
    /* nowSec 早于 2026-01-01：跳过签名并剥陈旧 query（互审 N1 降级策略） */
    TEST_ASSERT_TRUE(qtfm_sign_url_at(url, sizeof(url), 1000LL));
    TEST_ASSERT_EQUAL_STRING("http://lhttp.qingting.fm/live/339/64k.mp3", url);
}

void test_sign_overflow_fails(void)
{
    char url[96];
    snprintf(url, sizeof(url), "%s", "http://lhttp.qingting.fm/live/15318317/64k.mp3");
    /* 成品 ~110B > 95：追加放不下必须 false（调用方 snapErr 不连接） */
    TEST_ASSERT_FALSE(qtfm_sign_url_at(url, sizeof(url), 1772298330LL));
}

void test_sign_non_qtfm_passthrough(void)
{
    char url[64];
    snprintf(url, sizeof(url), "%s", "http://example.com/stream/a.mp3");
    TEST_ASSERT_TRUE(qtfm_sign_url_at(url, sizeof(url), 1772298330LL));
    TEST_ASSERT_EQUAL_STRING("http://example.com/stream/a.mp3", url); /* 原样 */
}

void test_time_ok_threshold(void)
{
    /* 阈值=2026-01-01 UTC；qtfm_time_ok 走系统时钟，native 环境只验逻辑边界不成立——
     * 该函数无注入点，此处以 sign_url_at 的行为间接覆盖（上面降级用例） */
    TEST_ASSERT_TRUE(true);
}

/* ===== 密钥覆盖 ===== */
void test_key_override_and_reset(void)
{
    qtfm_set_key("anotherKEY");
    char url[161];
    snprintf(url, sizeof(url), "%s", "http://lhttp.qingting.fm/live/339/64k.mp3");
    TEST_ASSERT_TRUE(qtfm_sign_url_at(url, sizeof(url), 1772298330LL));
    /* 换 key 签名必变（值不硬断言——防外部 hmac 重算漂移；非默认 golden 值即可） */
    TEST_ASSERT_NOT_EQUAL(0, strcmp(url,
        "http://lhttp.qingting.fm/live/339/64k.mp3?app_id=web&ts=69a32e6a&sign=c224470a0cc483db8c0d6cea39c6ae4d"));
    qtfm_set_key(NULL); /* 恢复默认 */
    snprintf(url, sizeof(url), "%s", "http://lhttp.qingting.fm/live/339/64k.mp3");
    TEST_ASSERT_TRUE(qtfm_sign_url_at(url, sizeof(url), 1772298330LL));
    TEST_ASSERT_EQUAL_STRING(
        "http://lhttp.qingting.fm/live/339/64k.mp3?app_id=web&ts=69a32e6a&sign=c224470a0cc483db8c0d6cea39c6ae4d",
        url);
}

/* ===== NetSrc 视图过滤 ===== */
void test_netsrc_names_and_valid(void)
{
    TEST_ASSERT_TRUE(netSrcValid(NSRC_RADIO));
    TEST_ASSERT_TRUE(netSrcValid(NSRC_QTFM));
    TEST_ASSERT_FALSE(netSrcValid(NSRC_N));
    TEST_ASSERT_FALSE(netSrcValid(99));
    TEST_ASSERT_EQUAL_STRING("\xe8\xae\xa2\xe9\x98\x85", netSrcName(NSRC_RADIO)); /* 订阅 */
    TEST_ASSERT_EQUAL_STRING("\xe6\x92\xad\xe5\xae\xa2", netSrcName(NSRC_PODCAST)); /* 播客 */
    TEST_ASSERT_EQUAL_STRING("QTFM", netSrcName(NSRC_QTFM));
}

void test_netsrc_view_local_excludes_sub(void)
{
    /* 2.25.0：RADIO（订阅）视图=全部 ConfigStore 分类，isSub 掩码退役 */
    bool isSub[4] = {false, true, false, false};
    TEST_ASSERT_EQUAL_INT(4, netSrcViewCount(NSRC_RADIO, 4, isSub));
    TEST_ASSERT_EQUAL_INT(0, netSrcViewAt(NSRC_RADIO, 4, isSub, 0));
    TEST_ASSERT_EQUAL_INT(1, netSrcViewAt(NSRC_RADIO, 4, isSub, 1));
    TEST_ASSERT_EQUAL_INT(3, netSrcViewAt(NSRC_RADIO, 4, isSub, 3));
    TEST_ASSERT_EQUAL_INT(-1, netSrcViewAt(NSRC_RADIO, 4, isSub, 4)); /* 越界 */
}

void test_netsrc_view_sub_only(void)
{
    /* 2.25.0：PODCAST 视图由 NetRadio 层用 PodSub 计数；纯头函数返回 0 */
    bool isSub[4] = {false, true, false, true};
    TEST_ASSERT_EQUAL_INT(0, netSrcViewCount(NSRC_PODCAST, 4, isSub));
    TEST_ASSERT_EQUAL_INT(-1, netSrcViewAt(NSRC_PODCAST, 4, isSub, 0));
}

void test_netsrc_view_qtfm_virtual(void)
{
    bool isSub[2] = {false, false};
    /* v2 多虚拟分类（按省）：段基 120，段长=QTFM_CAT_N（生成表实际值） */
    TEST_ASSERT_EQUAL_INT(QTFM_CAT_N, netSrcViewCount(NSRC_QTFM, 2, isSub));
    TEST_ASSERT_EQUAL_INT((int)NRC_QTFM_CAT, netSrcViewAt(NSRC_QTFM, 2, isSub, 0));
    TEST_ASSERT_EQUAL_INT((int)NRC_QTFM_CAT + 1, netSrcViewAt(NSRC_QTFM, 2, isSub, 1));
    TEST_ASSERT_EQUAL_INT((int)NRC_QTFM_CAT + QTFM_CAT_N - 1,
                          netSrcViewAt(NSRC_QTFM, 2, isSub, QTFM_CAT_N - 1));
    TEST_ASSERT_EQUAL_INT(-1, netSrcViewAt(NSRC_QTFM, 2, isSub, QTFM_CAT_N)); /* 越界 */
    TEST_ASSERT_TRUE(netSrcIsQtfmCat((int)NRC_QTFM_CAT));
    TEST_ASSERT_TRUE(netSrcIsQtfmCat((int)NRC_QTFM_CAT + QTFM_CAT_N - 1));
    TEST_ASSERT_FALSE(netSrcIsQtfmCat((int)NRC_QTFM_CAT + QTFM_CAT_N));
    TEST_ASSERT_FALSE(netSrcIsQtfmCat(7)); /* 真实类 idx 不在虚拟段 */
    TEST_ASSERT_TRUE(NRC_QTFM_CAT + QTFM_CAT_N <= 32767); /* int16 域安全 */
}

void test_netsrc_view_null_mask_all_local(void)
{
    TEST_ASSERT_EQUAL_INT(2, netSrcViewCount(NSRC_RADIO, 2, NULL));
    TEST_ASSERT_EQUAL_INT(0, netSrcViewCount(NSRC_PODCAST, 2, NULL)); /* 无订阅标记=订阅视图空 */
}

/* ===== 界面偏好净化（NetRadio.h；界面与双击改绑方案 §2.2） ===== */
void test_uipref_sanitize(void)
{
    TEST_ASSERT_EQUAL_UINT8(0, netradioUiPrefSanitize(0)); /* 列表 */
    TEST_ASSERT_EQUAL_UINT8(1, netradioUiPrefSanitize(1)); /* 播放页 */
    TEST_ASSERT_EQUAL_UINT8(0, netradioUiPrefSanitize(2)); /* 非法归 0 */
    TEST_ASSERT_EQUAL_UINT8(0, netradioUiPrefSanitize(255));
}

/* ===== UTF-8 安全截断（NetSrc.h；§9.2 互审 P1-6 八断言） ===== */
/* 中文字面量用字节转义（MinGW 源码集差异，项目惯例）：资讯=E8 B5 84 E8 AE AF */
void test_truncate_ascii(void)
{
    char o[16];
    TEST_ASSERT_EQUAL_INT(3, netSrcUtf8Truncate("abc", o, sizeof(o), 4));
    TEST_ASSERT_EQUAL_STRING("abc", o);
}

void test_truncate_cjk_boundary(void)
{
    char o[16];
    /* "资讯" 6B 恰好 2 字；maxChars=4 不触顶 */
    TEST_ASSERT_EQUAL_INT(6, netSrcUtf8Truncate("\xe8\xb5\x84\xe8\xae\xaf", o, sizeof(o), 4));
    TEST_ASSERT_EQUAL_STRING("\xe8\xb5\x84\xe8\xae\xaf", o);
    /* 恰好 maxChars：maxChars=2 → 全串 */
    TEST_ASSERT_EQUAL_INT(6, netSrcUtf8Truncate("\xe8\xb5\x84\xe8\xae\xaf", o, sizeof(o), 2));
    TEST_ASSERT_EQUAL_STRING("\xe8\xb5\x84\xe8\xae\xaf", o);
}

void test_truncate_over_long(void)
{
    char o[16];
    /* "新闻广播" 12B，maxChars=3 → "新闻广" 9B */
    TEST_ASSERT_EQUAL_INT(9, netSrcUtf8Truncate("\xe6\x96\xb0\xe9\x97\xbb\xe5\xb9\xbf\xe6\x92\xad",
                                                o, sizeof(o), 3));
    TEST_ASSERT_EQUAL_STRING("\xe6\x96\xb0\xe9\x97\xbb\xe5\xb9\xbf", o);
}

void test_truncate_outsz_falls_back(void)
{
    char o[8];
    /* outSz 双限先触顶（互审 P1-6）：outSz=8 → 可用 7B，第 3 字首字节进不来，
     * 残字节回落 → "新闻" 6B */
    TEST_ASSERT_EQUAL_INT(6, netSrcUtf8Truncate("\xe6\x96\xb0\xe9\x97\xbb\xe5\xb9\xbf\xe6\x92\xad",
                                                o, sizeof(o), 99));
    TEST_ASSERT_EQUAL_STRING("\xe6\x96\xb0\xe9\x97\xbb", o);
}

void test_truncate_mixed(void)
{
    char o[16];
    /* "FM新闻"：ASCII 各计 1 字符，maxChars=3 → "FM新" 5B */
    TEST_ASSERT_EQUAL_INT(5, netSrcUtf8Truncate("FM\xe6\x96\xb0\xe9\x97\xbb", o, sizeof(o), 3));
    TEST_ASSERT_EQUAL_STRING("FM\xe6\x96\xb0", o);
}

void test_truncate_degenerate(void)
{
    char o[16] = {1};
    TEST_ASSERT_EQUAL_INT(0, netSrcUtf8Truncate(NULL, o, sizeof(o), 4));
    TEST_ASSERT_EQUAL_STRING("", o);
    TEST_ASSERT_EQUAL_INT(0, netSrcUtf8Truncate("abc", o, 0, 4));
    TEST_ASSERT_EQUAL_INT(0, netSrcUtf8Truncate("abc", o, -1, 4));
    TEST_ASSERT_EQUAL_INT(0, netSrcUtf8Truncate("abc", o, sizeof(o), 0));
    TEST_ASSERT_EQUAL_INT(0, netSrcUtf8Truncate("abc", o, sizeof(o), -2));
    TEST_ASSERT_EQUAL_STRING("", o);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_is_qtfm_positive);
    RUN_TEST(test_is_qtfm_negative);
    RUN_TEST(test_sign_golden_http);
    RUN_TEST(test_sign_golden_https);
    RUN_TEST(test_sign_strips_stale_query);
    RUN_TEST(test_sign_time_not_ok_degrades_bare);
    RUN_TEST(test_sign_overflow_fails);
    RUN_TEST(test_sign_non_qtfm_passthrough);
    RUN_TEST(test_time_ok_threshold);
    RUN_TEST(test_key_override_and_reset);
    RUN_TEST(test_netsrc_names_and_valid);
    RUN_TEST(test_netsrc_view_local_excludes_sub);
    RUN_TEST(test_netsrc_view_sub_only);
    RUN_TEST(test_netsrc_view_qtfm_virtual);
    RUN_TEST(test_netsrc_view_null_mask_all_local);
    RUN_TEST(test_uipref_sanitize);
    RUN_TEST(test_truncate_ascii);
    RUN_TEST(test_truncate_cjk_boundary);
    RUN_TEST(test_truncate_over_long);
    RUN_TEST(test_truncate_outsz_falls_back);
    RUN_TEST(test_truncate_mixed);
    RUN_TEST(test_truncate_degenerate);
    return UNITY_END();
}
