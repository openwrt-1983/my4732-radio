/* 台标图纯逻辑单元测试（native + Unity；直接 include NetLogoLogic.h）
 * 覆盖：RGB888→565（互审 P0-2）/ 盒滤波落格映射（P0-1/P0-3）/ cover URL 白名单 / CL 校验。
 * 方案：docs/网络收音机台标图方案.md v1.2 §10。 */
#include <stdint.h>
#include <stdio.h>
#include <unity.h>
#include "../../../../lib/NetLogo/NetLogoLogic.h"

void setUp(void) {}
void tearDown(void) {}

/* ---- RGB888 → RGB565（LVGL 原生序，与播放页 RGB565() 宏同构） ---- */
void test_rgb565_primary(void)
{
    TEST_ASSERT_EQUAL_HEX16(0x0000, nlRgb565(0, 0, 0));
    TEST_ASSERT_EQUAL_HEX16(0xFFFF, nlRgb565(255, 255, 255));
    TEST_ASSERT_EQUAL_HEX16(0xF800, nlRgb565(255, 0, 0));
    TEST_ASSERT_EQUAL_HEX16(0x07E0, nlRgb565(0, 255, 0));
    TEST_ASSERT_EQUAL_HEX16(0x001F, nlRgb565(0, 0, 255));
}
void test_rgb565_channel_saturation(void)
{
    /* 5/6/5 位掩码：通道低位噪声不入 565（255 与 248/252/248 同值） */
    TEST_ASSERT_EQUAL_HEX16(nlRgb565(248, 252, 248), nlRgb565(255, 255, 255));
    TEST_ASSERT_EQUAL_HEX16(0x0000, nlRgb565(7, 3, 7)); /* 全落在被裁位段 */
}

/* ---- 源像素 → 瓦片落格 ---- */
void test_tile_map_400(void)
{
    int tx, ty;
    nlTileMap(400, 400, 0, 0, &tx, &ty);
    TEST_ASSERT_EQUAL(0, tx);
    TEST_ASSERT_EQUAL(0, ty);
    nlTileMap(400, 400, 399, 399, &tx, &ty);
    TEST_ASSERT_EQUAL(NL_TILE_W - 1, tx);
    TEST_ASSERT_EQUAL(NL_TILE_H - 1, ty);
    nlTileMap(400, 400, 200, 200, &tx, &ty);
    TEST_ASSERT_EQUAL(NL_TILE_W / 2, tx);
    TEST_ASSERT_EQUAL(NL_TILE_H / 2, ty);
    nlTileMap(400, 400, 100, 300, &tx, &ty);
    TEST_ASSERT_EQUAL(NL_TILE_W / 4, tx);
    TEST_ASSERT_EQUAL(3 * NL_TILE_H / 4, ty);
}
void test_tile_map_odd_size_in_range(void)
{
    /* 异形图 684×583：四角与全域扫掠均不越界（P0-3 尺寸非常数防线） */
    int tx, ty;
    nlTileMap(684, 583, 683, 582, &tx, &ty);
    TEST_ASSERT_EQUAL(NL_TILE_W - 1, tx);
    TEST_ASSERT_EQUAL(NL_TILE_H - 1, ty);
    nlTileMap(684, 583, 0, 0, &tx, &ty);
    TEST_ASSERT_EQUAL(0, tx);
    TEST_ASSERT_EQUAL(0, ty);
    for (int y = 0; y < 583; y += 7)
        for (int x = 0; x < 684; x += 11)
        {
            nlTileMap(684, 583, x, y, &tx, &ty);
            TEST_ASSERT_TRUE(tx >= 0 && tx < NL_TILE_W);
            TEST_ASSERT_TRUE(ty >= 0 && ty < NL_TILE_H);
        }
}

/* ---- cover URL 白名单（scheme==http 且 host 严格等值 pic.qtfm.cn） ---- */
void test_cover_url_ok(void)
{
    TEST_ASSERT_TRUE(nlCoverUrlOk("http://pic.qtfm.cn/2015/0514/2015051417385422.jpg"));
    TEST_ASSERT_TRUE(nlCoverUrlOk("http://pic.qtfm.cn"));          /* 裸 host（防御性） */
    TEST_ASSERT_TRUE(nlCoverUrlOk("http://pic.qtfm.cn/a.jpeg"));   /* 2023 实测扩展名 */
}
void test_cover_url_reject(void)
{
    TEST_ASSERT_FALSE(nlCoverUrlOk(NULL));
    TEST_ASSERT_FALSE(nlCoverUrlOk(""));
    TEST_ASSERT_FALSE(nlCoverUrlOk("https://pic.qtfm.cn/a.jpg"));      /* scheme 门 */
    TEST_ASSERT_FALSE(nlCoverUrlOk("http://evil.com/a.jpg"));          /* 域门 */
    TEST_ASSERT_FALSE(nlCoverUrlOk("http://pic.qtfm.cn.evil.com/a"));  /* 后缀伪装 */
    TEST_ASSERT_FALSE(nlCoverUrlOk("http://apic.qtfm.cn/a.jpg"));      /* 前缀伪装 */
    TEST_ASSERT_FALSE(nlCoverUrlOk("httpr://pic.qtfm.cn/a.jpg"));      /* scheme 前缀近似 */
}

/* ---- Content-Length 校验 ---- */
void test_cl_ok(void)
{
    TEST_ASSERT_TRUE(nlClOk(31858, 64 * 1024));   /* 实测北京新闻广播封面 */
    TEST_ASSERT_TRUE(nlClOk(64 * 1024, 64 * 1024)); /* 恰好上限 */
    TEST_ASSERT_FALSE(nlClOk(-1, 64 * 1024));     /* 无 CL/chunked（getSize()=-1） */
    TEST_ASSERT_FALSE(nlClOk(0, 64 * 1024));
    TEST_ASSERT_FALSE(nlClOk(64 * 1024 + 1, 64 * 1024)); /* 超限 */
}

/* ---- cover 字段提取（替 JSON DOM；实测响应格式） ---- */
void test_extract_cover_live_shape(void)
{
    /* 实测响应的骨架（字段顺序/相邻字段与 2026-10-03 抓包一致） */
    const char *resp = "{\"Success\":\"ok\",\"Data\":{\"id\":339,\"title\":\"北京新闻广播\","
                       "\"cover\":\"http://pic.qtfm.cn/2015/0514/2015051417385422.jpg\","
                       "\"description\":\"频率简介\",\"cms_category_id\":5}}";
    char out[192];
    TEST_ASSERT_TRUE(nlExtractCover(resp, strlen(resp), out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("http://pic.qtfm.cn/2015/0514/2015051417385422.jpg", out);
}
void test_extract_cover_reject(void)
{
    char out[192];
    TEST_ASSERT_FALSE(nlExtractCover(NULL, 10, out, sizeof(out)));
    TEST_ASSERT_FALSE(nlExtractCover("{\"Data\":{}}", 11, out, sizeof(out)));      /* 无字段 */
    TEST_ASSERT_FALSE(nlExtractCover("{\"cover\":\"", 10, out, sizeof(out)));      /* 未闭合 */
    TEST_ASSERT_FALSE(nlExtractCover("{\"cover\":\"http://x\"}", 17, out, 4));     /* 容量不足 */
    /* title 内含 "cover 字样不误命中（前面无引号起始） */
    TEST_ASSERT_FALSE(nlExtractCover("{\"title\":\"xcover:\\\"y\"}", 18, out, sizeof(out)));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_rgb565_primary);
    RUN_TEST(test_rgb565_channel_saturation);
    RUN_TEST(test_tile_map_400);
    RUN_TEST(test_tile_map_odd_size_in_range);
    RUN_TEST(test_cover_url_ok);
    RUN_TEST(test_cover_url_reject);
    RUN_TEST(test_cl_ok);
    RUN_TEST(test_extract_cover_live_shape);
    RUN_TEST(test_extract_cover_reject);
    return UNITY_END();
}
