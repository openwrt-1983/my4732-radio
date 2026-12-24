/* 播客订阅链接识别纯逻辑单元测试（native + Unity；直接 include 头文件）
 * 覆盖：喜马专辑 id 提取（正常/.xml/子域/端口/查询串/反例/溢出）+
 *       .xml 后缀判定（查询串/片段/大小写/边界）。 */
#include <stdint.h>
#include <string.h>
#include <unity.h>
#include "../../../../lib/PodSub/PodSubUrlLogic.h"

void setUp(void) {}
void tearDown(void) {}

void test_album_id_positive(void)
{
    TEST_ASSERT_EQUAL_UINT32(40065770u, podsubParseXimalayaAlbumId("http://www.ximalaya.com/album/40065770.xml"));
    TEST_ASSERT_EQUAL_UINT32(41565534u, podsubParseXimalayaAlbumId("https://www.ximalaya.com/album/41565534"));
    TEST_ASSERT_EQUAL_UINT32(18611240u, podsubParseXimalayaAlbumId("https://ximalaya.com/album/18611240"));
    TEST_ASSERT_EQUAL_UINT32(123u, podsubParseXimalayaAlbumId("https://m.ximalaya.com/album/123"));
    TEST_ASSERT_EQUAL_UINT32(555u, podsubParseXimalayaAlbumId("https://www.ximalaya.com/album/555?from=rss"));
    TEST_ASSERT_EQUAL_UINT32(666u, podsubParseXimalayaAlbumId("http://www.ximalaya.com:8080/album/666"));
    TEST_ASSERT_EQUAL_UINT32(777u, podsubParseXimalayaAlbumId("https://www.ximalaya.com/album/777/"));
}

void test_album_id_negative(void)
{
    TEST_ASSERT_EQUAL_UINT32(0u, podsubParseXimalayaAlbumId(NULL));
    TEST_ASSERT_EQUAL_UINT32(0u, podsubParseXimalayaAlbumId(""));
    TEST_ASSERT_EQUAL_UINT32(0u, podsubParseXimalayaAlbumId("http://example.com/album/123"));
    TEST_ASSERT_EQUAL_UINT32(0u, podsubParseXimalayaAlbumId("http://notximalaya.com/album/123"));
    TEST_ASSERT_EQUAL_UINT32(0u, podsubParseXimalayaAlbumId("http://ximalaya.com.evil.com/album/123"));
    TEST_ASSERT_EQUAL_UINT32(0u, podsubParseXimalayaAlbumId("http://www.ximalaya.com/track/123"));
    TEST_ASSERT_EQUAL_UINT32(0u, podsubParseXimalayaAlbumId("http://www.ximalaya.com/album/"));
    TEST_ASSERT_EQUAL_UINT32(0u, podsubParseXimalayaAlbumId("http://www.ximalaya.com/album/abc"));
    TEST_ASSERT_EQUAL_UINT32(0u, podsubParseXimalayaAlbumId("http://www.ximalaya.com/album/1234567890")); /* 10 位溢出 */
    TEST_ASSERT_EQUAL_UINT32(0u, podsubParseXimalayaAlbumId("www.ximalaya.com/album/123")); /* 无 scheme */
}

void test_xml_suffix(void)
{
    TEST_ASSERT_TRUE(podsubUrlHasXmlSuffix("http://www.ximalaya.com/album/1.xml"));
    TEST_ASSERT_TRUE(podsubUrlHasXmlSuffix("https://a.com/f.xml?x=1"));
    TEST_ASSERT_TRUE(podsubUrlHasXmlSuffix("https://a.com/f.xml#frag"));
    TEST_ASSERT_FALSE(podsubUrlHasXmlSuffix("https://www.ximalaya.com/album/41565534"));
    TEST_ASSERT_FALSE(podsubUrlHasXmlSuffix("https://a.com/f.XML"));
    TEST_ASSERT_FALSE(podsubUrlHasXmlSuffix(NULL));
    TEST_ASSERT_FALSE(podsubUrlHasXmlSuffix("xml"));
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_album_id_positive);
    RUN_TEST(test_album_id_negative);
    RUN_TEST(test_xml_suffix);
    return UNITY_END();
}
