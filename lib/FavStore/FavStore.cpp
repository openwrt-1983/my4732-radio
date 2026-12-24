/**
 * @file FavStore.cpp
 * @brief 收藏存取纯逻辑核（RAM 唯一真源 + 回调持久化；native 可测）
 */
#include "FavStore.h"
#include <string.h>

static FavItem s_items[FAV_MAX];
static int s_n = 0;
static FavSaveFn s_save = NULL;

static bool sameNet(const FavItem *a, const FavItem *b)
{
    return a->net.src == b->net.src && a->net.catId == b->net.catId && a->net.stnId == b->net.stnId;
}

static bool sameItem(const FavItem *a, const FavItem *b)
{
    if (a->type != b->type) return false;
    if (a->type == 0) return a->radio.band == b->radio.band && a->radio.freqKhz == b->radio.freqKhz;
    return sameNet(a, b);
}

/* 按去重键探针查下标（-1=无）；切换收藏的查/删共用（收藏功能补全 §1） */
static int findIdx(const FavItem *probe)
{
    for (int i = 0; i < s_n; i++)
        if (sameItem(&s_items[i], probe)) return i;
    return -1;
}

void favStoreInit(FavLoadFn load, FavSaveFn save)
{
    s_save = save;
    s_n = 0;
    if (load)
    {
        uint8_t n = 0;
        if (load(&n, s_items) && n <= FAV_MAX)
            s_n = n;
        else
            s_n = 0; /* 无存档/脏值→空表（读取侧回退） */
    }
}

int favStoreCount(void) { return s_n; }

const FavItem *favStoreGet(int idx)
{
    if (idx < 0 || idx >= s_n) return NULL;
    return &s_items[idx];
}

bool favStoreHasRadio(uint8_t band, uint32_t freqKhz)
{
    FavItem probe;
    memset(&probe, 0, sizeof(probe));
    probe.type = 0;
    probe.radio.band = band;
    probe.radio.freqKhz = freqKhz;
    for (int i = 0; i < s_n; i++)
        if (sameItem(&s_items[i], &probe)) return true;
    return false;
}

FavResult favStoreAdd(const FavItem *it)
{
    for (int i = 0; i < s_n; i++)
        if (sameItem(&s_items[i], it)) return FAV_DUP;
    if (s_n >= FAV_MAX) return FAV_FULL;
    /* 插头部（新收藏最常回放）；尾部腾位后整体后移 */
    memmove(&s_items[1], &s_items[0], (size_t)s_n * sizeof(FavItem));
    s_items[0] = *it;
    s_n++;
    if (s_save) s_save((uint8_t)s_n, s_items);
    return FAV_OK;
}

bool favStoreDel(int idx)
{
    if (idx < 0 || idx >= s_n) return false;
    memmove(&s_items[idx], &s_items[idx + 1], (size_t)(s_n - 1 - idx) * sizeof(FavItem));
    s_n--;
    if (s_save) s_save((uint8_t)s_n, s_items);
    return true;
}

/* ===== 收藏功能补全（docs/收藏功能补全方案.md §1）：按去重键查/删 ===== */
bool favStoreHasNet(uint8_t src, uint16_t catId, uint32_t stnId)
{
    FavItem probe;
    memset(&probe, 0, sizeof(probe));
    probe.type = 1;
    probe.net.src = src;
    probe.net.catId = catId;
    probe.net.stnId = stnId;
    return findIdx(&probe) >= 0;
}

bool favStoreDelRadio(uint8_t band, uint32_t freqKhz)
{
    FavItem probe;
    memset(&probe, 0, sizeof(probe));
    probe.type = 0;
    probe.radio.band = band;
    probe.radio.freqKhz = freqKhz;
    int idx = findIdx(&probe);
    return idx >= 0 && favStoreDel(idx);
}

bool favStoreDelNet(uint8_t src, uint16_t catId, uint32_t stnId)
{
    FavItem probe;
    memset(&probe, 0, sizeof(probe));
    probe.type = 1;
    probe.net.src = src;
    probe.net.catId = catId;
    probe.net.stnId = stnId;
    int idx = findIdx(&probe);
    return idx >= 0 && favStoreDel(idx);
}
