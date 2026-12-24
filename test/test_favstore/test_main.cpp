/**
 * @file test_main.cpp
 * @brief 收藏存取纯逻辑核单元测试（native + Unity）
 *
 * 运行：pio test -e native（docs/物理按键与收藏方案.md §12）
 * 覆盖：空表起步/装载回调；radio 与 net 去重键；插头部顺序；上限 FAV_MAX；删除；
 * 持久化回调往返；64B 定长布局。
 */
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "FavStore.h"
#include <unity.h>

static FavItem s_saved[FAV_MAX];
static uint8_t s_savedN = 0;
static int s_saveCalls = 0;

static bool tLoad(uint8_t *n, FavItem *items)
{
    if (s_savedN == 0 || s_savedN > FAV_MAX) return false; /* 脏档拒装（设备侧 favNvsLoad 同守卫） */
    *n = s_savedN;
    memcpy(items, s_saved, sizeof(FavItem) * s_savedN);
    return true;
}
static void tSave(uint8_t n, const FavItem *items)
{
    s_saveCalls++;
    s_savedN = n;
    memcpy(s_saved, items, sizeof(FavItem) * n);
}

static FavItem mkRadio(uint8_t band, uint32_t f)
{
    FavItem it;
    memset(&it, 0, sizeof(it));
    it.type = 0;
    it.radio.band = band;
    it.radio.freqKhz = f;
    return it;
}
static FavItem mkNet(uint8_t src, uint16_t catId, uint32_t stnId)
{
    FavItem it;
    memset(&it, 0, sizeof(it));
    it.type = 1;
    it.net.src = src;
    it.net.catId = catId;
    it.net.stnId = stnId;
    snprintf(it.name, sizeof(it.name), "st%u", (unsigned)stnId);
    return it;
}

void test_layout_64b(void)
{
    TEST_ASSERT_EQUAL(64, (int)sizeof(FavItem));
    TEST_ASSERT_EQUAL(48, (int)sizeof(((FavItem *)0)->name));
}

void test_empty_start(void)
{
    favStoreInit(NULL, NULL);
    TEST_ASSERT_EQUAL(0, favStoreCount());
    TEST_ASSERT_NULL(favStoreGet(0));
}

void test_add_and_head_order(void)
{
    favStoreInit(NULL, NULL);
    FavItem a = mkRadio(0, 98100);
    strcpy(a.name, "A");
    FavItem b = mkRadio(6, 549);
    strcpy(b.name, "B");
    TEST_ASSERT_EQUAL(FAV_OK, favStoreAdd(&a));
    TEST_ASSERT_EQUAL(FAV_OK, favStoreAdd(&b));
    TEST_ASSERT_EQUAL(2, favStoreCount());
    TEST_ASSERT_EQUAL_STRING("B", favStoreGet(0)->name); /* 新收藏插头部 */
    TEST_ASSERT_EQUAL_STRING("A", favStoreGet(1)->name);
}

void test_dup_radio_same_band_freq(void)
{
    favStoreInit(NULL, NULL);
    FavItem a = mkRadio(0, 98100);
    TEST_ASSERT_EQUAL(FAV_OK, favStoreAdd(&a));
    TEST_ASSERT_EQUAL(FAV_DUP, favStoreAdd(&a));
    FavItem c = mkRadio(6, 98100); /* 同频率不同波段=不同条目 */
    TEST_ASSERT_EQUAL(FAV_OK, favStoreAdd(&c));
    TEST_ASSERT_EQUAL(2, favStoreCount());
}

void test_dup_net_key(void)
{
    favStoreInit(NULL, NULL);
    FavItem a = mkNet(NSRC_QTFM, 121, 15318317u);
    TEST_ASSERT_EQUAL(FAV_OK, favStoreAdd(&a));
    TEST_ASSERT_EQUAL(FAV_DUP, favStoreAdd(&a));
    FavItem b = mkNet(NSRC_RADIO, 121, 15318317u); /* 同 id 不同源=不同条目 */
    TEST_ASSERT_EQUAL(FAV_OK, favStoreAdd(&b));
    FavItem c = mkNet(NSRC_QTFM, 122, 15318317u);  /* 同 cid 不同类=不同条目 */
    TEST_ASSERT_EQUAL(FAV_OK, favStoreAdd(&c));
    TEST_ASSERT_EQUAL(3, favStoreCount());
}

void test_full_at_max(void)
{
    favStoreInit(NULL, NULL);
    for (uint32_t i = 0; i < FAV_MAX; i++)
    {
        FavItem it = mkRadio(0, 88000 + i * 10);
        TEST_ASSERT_EQUAL(FAV_OK, favStoreAdd(&it));
    }
    FavItem over = mkRadio(0, 108000);
    TEST_ASSERT_EQUAL(FAV_FULL, favStoreAdd(&over));
    TEST_ASSERT_EQUAL(FAV_MAX, favStoreCount());
}

void test_delete(void)
{
    favStoreInit(NULL, NULL);
    FavItem a = mkRadio(0, 98100);
    FavItem b = mkRadio(6, 549);
    FavItem c = mkNet(NSRC_PODCAST, 3, 77);
    favStoreAdd(&a);
    favStoreAdd(&b);
    favStoreAdd(&c);
    TEST_ASSERT_TRUE(favStoreDel(1)); /* 删中间（b） */
    TEST_ASSERT_EQUAL(2, favStoreCount());
    /* 头插序：add a,b,c → c,b,a；del(1) 删 b → 剩 c(头),a(尾) */
    TEST_ASSERT_EQUAL(1, favStoreGet(0)->type);       /* c=net */
    TEST_ASSERT_EQUAL(0, favStoreGet(1)->type);       /* a=radio */
    TEST_ASSERT_EQUAL(98100, favStoreGet(1)->radio.freqKhz);
    TEST_ASSERT_FALSE(favStoreDel(5));
    TEST_ASSERT_FALSE(favStoreDel(-1));
}

void test_persist_roundtrip(void)
{
    s_savedN = 0;
    s_saveCalls = 0;
    favStoreInit(tLoad, tSave);
    FavItem a = mkRadio(0, 98100);
    strcpy(a.name, "FM 98.1MHz");
    favStoreAdd(&a);
    TEST_ASSERT_EQUAL(1, s_saveCalls);
    /* 重建（模拟冷启动装载） */
    favStoreInit(tLoad, tSave);
    TEST_ASSERT_EQUAL(1, favStoreCount());
    TEST_ASSERT_EQUAL_STRING("FM 98.1MHz", favStoreGet(0)->name);
    TEST_ASSERT_EQUAL(98100, favStoreGet(0)->radio.freqKhz);
    TEST_ASSERT_TRUE(favStoreHasRadio(0, 98100));
    TEST_ASSERT_FALSE(favStoreHasRadio(0, 99900));
}

void test_load_dirty_rejected(void)
{
    /* 计数>FAV_MAX 的脏档→当无存档（空表起步） */
    s_savedN = 200;
    favStoreInit(tLoad, tSave);
    TEST_ASSERT_EQUAL(0, favStoreCount());
    s_savedN = 0;
}

/* ===== 收藏功能补全（docs/收藏功能补全方案.md §1/§6）：按去重键查/删 ===== */

void test_has_net_key(void)
{
    s_savedN = 0; /* 静态存档跨用例残留复位（test_persist_roundtrip 同纪律） */
    favStoreInit(tLoad, tSave);
    FavItem a = mkNet(NSRC_RADIO, 7, 42);
    favStoreAdd(&a);
    TEST_ASSERT_TRUE(favStoreHasNet(NSRC_RADIO, 7, 42));
    TEST_ASSERT_FALSE(favStoreHasNet(NSRC_RADIO, 7, 43)); /* 台 id 不匹配 */
    TEST_ASSERT_FALSE(favStoreHasNet(NSRC_RADIO, 8, 42)); /* 类 id 不匹配 */
    TEST_ASSERT_FALSE(favStoreHasNet(NSRC_QTFM, 7, 42));  /* 源不匹配 */
    TEST_ASSERT_FALSE(favStoreHasNet(NSRC_RADIO, 0, 0));  /* 空表键 */
}

void test_del_by_key_radio(void)
{
    s_savedN = 0; /* 静态存档跨用例残留复位（test_persist_roundtrip 同纪律） */
    favStoreInit(tLoad, tSave);
    FavItem a = mkRadio(0, 98100), b = mkRadio(6, 549);
    favStoreAdd(&a);
    favStoreAdd(&b);
    TEST_ASSERT_FALSE(favStoreDelRadio(0, 99900)); /* 未收藏 */
    TEST_ASSERT_TRUE(favStoreDelRadio(6, 549));
    TEST_ASSERT_EQUAL(1, favStoreCount());
    TEST_ASSERT_EQUAL(98100, favStoreGet(0)->radio.freqKhz); /* 搬移后剩头部 */
    TEST_ASSERT_FALSE(favStoreHasRadio(6, 549));
    TEST_ASSERT_FALSE(favStoreDelRadio(6, 549)); /* 再删=未收藏 */
}

void test_del_by_key_net(void)
{
    s_savedN = 0; /* 静态存档跨用例残留复位（test_persist_roundtrip 同纪律） */
    favStoreInit(tLoad, tSave);
    FavItem a = mkNet(NSRC_RADIO, 7, 42), b = mkNet(NSRC_QTFM, 121, 339);
    favStoreAdd(&a);
    favStoreAdd(&b);
    TEST_ASSERT_TRUE(favStoreHasNet(NSRC_QTFM, 121, 339));
    TEST_ASSERT_TRUE(favStoreDelNet(NSRC_RADIO, 7, 42));
    TEST_ASSERT_EQUAL(1, favStoreCount());
    TEST_ASSERT_EQUAL(NSRC_QTFM, favStoreGet(0)->net.src);
    TEST_ASSERT_FALSE(favStoreDelNet(NSRC_RADIO, 7, 42));
}

void test_toggle_rehead_and_refill(void)
{
    s_savedN = 0; /* 静态存档跨用例残留复位（test_persist_roundtrip 同纪律） */
    /* 切换语义：删后重藏=头插置顶；满 32 后删一可再藏；去重仍生效 */
    favStoreInit(tLoad, tSave);
    for (uint32_t i = 0; i < FAV_MAX; i++)
    {
        FavItem it = mkRadio(0, 87500 + i * 100);
        TEST_ASSERT_EQUAL(FAV_OK, favStoreAdd(&it));
    }
    TEST_ASSERT_EQUAL(FAV_MAX, favStoreCount());
    TEST_ASSERT_TRUE(favStoreDelRadio(0, 87500)); /* 删最老（尾部） */
    TEST_ASSERT_EQUAL(FAV_MAX - 1, favStoreCount());
    FavItem re = mkRadio(0, 87500);
    TEST_ASSERT_EQUAL(FAV_OK, favStoreAdd(&re)); /* 腾位后可再藏 */
    TEST_ASSERT_EQUAL(FAV_MAX, favStoreCount());
    TEST_ASSERT_EQUAL(87500, favStoreGet(0)->radio.freqKhz); /* 重藏置顶 */
    TEST_ASSERT_EQUAL(FAV_DUP, favStoreAdd(&re));            /* 去重仍生效 */
}

void setUp(void) {}
void tearDown(void) {}

int main()
{
    UNITY_BEGIN();
    RUN_TEST(test_layout_64b);
    RUN_TEST(test_empty_start);
    RUN_TEST(test_add_and_head_order);
    RUN_TEST(test_dup_radio_same_band_freq);
    RUN_TEST(test_dup_net_key);
    RUN_TEST(test_full_at_max);
    RUN_TEST(test_delete);
    RUN_TEST(test_persist_roundtrip);
    RUN_TEST(test_load_dirty_rejected);
    RUN_TEST(test_has_net_key);
    RUN_TEST(test_del_by_key_radio);
    RUN_TEST(test_del_by_key_net);
    RUN_TEST(test_toggle_rehead_and_refill);
    return UNITY_END();
}
