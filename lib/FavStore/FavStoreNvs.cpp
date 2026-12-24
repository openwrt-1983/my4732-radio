/**
 * @file FavStoreNvs.cpp
 * @brief 收藏持久化设备侧实现（NVS namespace "fav"；仅 ARDUINO 链编译——sim/native
 * 由装配处注册 RAM 实现，本文件不参与）
 *
 * 契约（方案 §8）：ver u8=1 / n u8 / items blob=FAV_MAX×64B；**先 blob 后计数**
 * （OtaAgent missbuf 纪律，防半写：崩溃时最坏=新条目缺失，绝不出现计数>数据）。
 */
#if defined(ARDUINO)
#include <Preferences.h>
#include "FavStore.h"

static bool favKeyEq(const FavItem &a, const FavItem &b)
{
    if (a.type != b.type) return false;
    if (a.type == 0) return a.radio.band == b.radio.band && a.radio.freqKhz == b.radio.freqKhz;
    return a.net.src == b.net.src && a.net.catId == b.net.catId && a.net.stnId == b.net.stnId;
}

static uint8_t favMigrateV1(uint8_t cnt, FavItem *items)
{
    /* 2.25.0 源重命名：旧 src=1（老订阅/RbSync）→ src=0（新订阅/电台目录）；
     * 老 src=0（本地）已是 0。迁移后保首去重（两批收藏可能指向同一台）。 */
    uint8_t n = 0;
    for (uint8_t i = 0; i < cnt; i++)
    {
        FavItem it = items[i];
        if (it.type == 1 && it.net.src == NSRC_PODCAST) it.net.src = NSRC_RADIO;
        bool dup = false;
        for (uint8_t k = 0; k < n; k++)
            if (favKeyEq(items[k], it)) { dup = true; break; }
        if (!dup) items[n++] = it;
    }
    return n;
}

static bool favNvsLoad(uint8_t *n, FavItem *items)
{
    Preferences p;
    if (!p.begin("fav", true)) return false;
    uint8_t ver = p.getUChar("ver", 1);
    uint8_t cnt = p.getUChar("n", 0);
    size_t got = p.getBytes("items", items, FAV_MAX * sizeof(FavItem));
    p.end();
    if (cnt > FAV_MAX || got != cnt * sizeof(FavItem))
        return false; /* 计数与 blob 长度失配→当无存档（读取侧回退空表） */
    if (ver < 2)
    {
        cnt = favMigrateV1(cnt, items);
        /* 迁移结果立即回写（先 blob 后计数，最后 ver；下次开机不再重跑） */
        Preferences w;
        if (w.begin("fav", false))
        {
            w.putBytes("items", items, (size_t)cnt * sizeof(FavItem));
            w.putUChar("n", cnt);
            w.putUChar("ver", 2);
            w.end();
        }
    }
    *n = cnt;
    return true;
}

static void favNvsSave(uint8_t n, const FavItem *items)
{
    Preferences p;
    p.begin("fav", false);
    p.putBytes("items", items, (size_t)n * sizeof(FavItem)); /* 先 blob */
    p.putUChar("n", n);                                      /* 后计数 */
    p.putUChar("ver", 2);
    p.end();
}

/* main.cpp setup 调用：注册设备侧持久化 */
void favStoreNvsAttach(void)
{
    favStoreInit(favNvsLoad, favNvsSave);
}
#endif
