#include <string.h>
#include <unity.h>
#include "../../../../lib/Weather/WeatherRegion.h"
void setUp(void) {} void tearDown(void) {}
void test_code_valid(void)
{
    TEST_ASSERT_TRUE(wxRegionValidCode("101090601"));
    TEST_ASSERT_TRUE(wxRegionValidCode("101010100"));
    TEST_ASSERT_FALSE(wxRegionValidCode("10106"));      /* 太短 */
    TEST_ASSERT_FALSE(wxRegionValidCode("1010906011234")); /* 太长 */
    TEST_ASSERT_FALSE(wxRegionValidCode("1010906a1"));  /* 非数字 */
    TEST_ASSERT_FALSE(wxRegionValidCode(""));
}
void test_url_build(void)
{
    char url[96];
    TEST_ASSERT_TRUE(wxRegionBuildItboyUrl("101090601", url, sizeof(url)));
    TEST_ASSERT_EQUAL_STRING("http://t.weather.itboy.net/api/weather/city/101090601", url);
    TEST_ASSERT_TRUE(wxRegionBuildItboyUrl("101010100", url, sizeof(url)));
    TEST_ASSERT_EQUAL_STRING("http://t.weather.itboy.net/api/weather/city/101010100", url);
    TEST_ASSERT_FALSE(wxRegionBuildItboyUrl("abc", url, sizeof(url)));
}
int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_code_valid);
    RUN_TEST(test_url_build);
    return UNITY_END();
}