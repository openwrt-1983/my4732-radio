/**
 * @file FavStore.h
 * @brief 跨域收藏存取（docs/物理按键与收藏方案.md §9）：纯逻辑核 + 持久化回调注入
 *
 * 条目 = 收音机（波段+频率）或 网收（源+类 id+台 id），冗余名称 48B（UTF-8 安全截断
 * 由调用侧走 netSrcUtf8Truncate——本模块只存取不改写）。新条目插头部；去重键：
 * radio=band+freqKhz / net=src+catId+stnId。
 *
 * 持久化经回调注入（平台解耦，互审 P1-9）：设备侧注册 NVS 实现（FavStoreNvs.cpp 经
 * main.cpp 装配）、sim 注册 RAM 实现、native 测试直接用（load=NULL=空表起步）。
 * 存储契约（设备侧 NVS）：namespace "fav"，ver u8=1 / n u8 / items blob=32×64B，
 * **先 blob 后计数**（防半写，OtaAgent missbuf 纪律）。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "NetSrc.h" /* NSRC_* + netSrcUtf8Truncate（纯头，三端可用） */

#ifdef __cplusplus
extern "C" {
#endif

#define FAV_MAX 32
#define FAV_NAME_MAX 48

typedef struct
{
    uint8_t type; /* 0=收音机 1=网收 */
    union
    {
        struct
        {
            uint8_t band;      /* RadioBandId */
            uint32_t freqKhz;  /* kHz */
        } radio;
        struct
        {
            uint8_t src;      /* NSRC_RADIO / NSRC_PODCAST / NSRC_QTFM */
            uint16_t catId;   /* 类 id（QTFM=虚拟类号 120..132） */
            uint32_t stnId;   /* 台 id（QTFM=cid u32；本地/订阅=ConfigStore 台 id u16） */
        } net;
    };
    char name[FAV_NAME_MAX]; /* 存时冗余名称（渲染零反查、死条目可辨认） */
    uint8_t rsv[4];          /* 显式填充至 64B（互审 P0-3：自然布局 60B；blob 长度一律 sizeof） */
} FavItem;

static_assert(sizeof(FavItem) == 64, "FavItem 须为 64B 定长（NVS blob stride 与迁移布局依赖）");

typedef enum
{
    FAV_OK = 0,
    FAV_DUP, /* 已收藏过（去重键命中） */
    FAV_FULL /* 满 32 条 */
} FavResult;

/* 持久化回调：load 返回 false=无存档（空表起步）；save 全量重写（低频人手操作） */
typedef bool (*FavLoadFn)(uint8_t *n, FavItem *items);
typedef void (*FavSaveFn)(uint8_t n, const FavItem *items);

void favStoreInit(FavLoadFn load, FavSaveFn save);

int favStoreCount(void);              /* 当前条数 */
const FavItem *favStoreGet(int idx);  /* 按序读（NULL=越界） */
FavResult favStoreAdd(const FavItem *it); /* 插头部；去重；满=FAV_FULL */
bool favStoreDel(int idx);            /* 删指定条（idx 越界 false） */
bool favStoreHasRadio(uint8_t band, uint32_t freqKhz); /* 去重查询（toast「已收藏过」判定） */
/* 收藏功能补全（docs/收藏功能补全方案.md §1）：按去重键查/删，支撑菜单入口切换收藏 */
bool favStoreHasNet(uint8_t src, uint16_t catId, uint32_t stnId);
bool favStoreDelRadio(uint8_t band, uint32_t freqKhz); /* 删命中条（false=未收藏） */
bool favStoreDelNet(uint8_t src, uint16_t catId, uint32_t stnId);

#ifdef __cplusplus
}
#endif
