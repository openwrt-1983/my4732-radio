/* 播放源模型——三源枚举与纯逻辑视图过滤（docs/三源订阅化方案.md）
 * 真实分类 idx = 0..N-1（ConfigStore 电台目录）；QTFM 虚拟分类段 = 120..；
 * 播客虚拟分类段 = 160..（PodSub feed 序，最多 4）。
 * 视图归属：RADIO=全部 ConfigStore 分类（订阅）；PODCAST=PodSub 主题（播客）；
 * QTFM=虚拟分类段。2.25.0 起原「本地」改名「订阅」、原「订阅」槽改「播客」，
 * 枚举值不变（0/1/2）以兼容 NVS/收藏数值。 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "QtfmStations.h" /* 生成的分类/台表（同目录；QTFM 分支直接取 QTFM_CAT_N） */

#ifdef __cplusplus
extern "C" {
#endif

#define NRC_QTFM_CAT 120 /* QTFM 虚拟分类段基址（方案 §3.2） */
#define NRC_POD_CAT 160  /* 播客虚拟分类段基址（160..175，避开 QTFM 120..132；2.26.17 FEED_MAX 4→16 同步扩——镜像不同步=s_catLast 越界写穿，2.25.1 先例） */
#define NRC_POD_FEED_MAX 16

enum NetSrc : uint8_t
{
    NSRC_RADIO = 0,   /* 订阅：ConfigStore 电台目录（原 NSRC_LOCAL） */
    NSRC_PODCAST = 1, /* 播客：PodSub 主题/节目（原 NSRC_SUB 槽） */
    NSRC_QTFM = 2,    /* QTFM 内置源（虚拟分类段） */
    NSRC_N = 3
};

/* 实现随头（三端单文件；消费方 NetRadio/NetRadioUI/radio_stub/native 测试） */

static inline bool netSrcValid(uint8_t src) { return src < NSRC_N; }

static inline const char *netSrcName(uint8_t src)
{
    /* 短名（用户定名 2026-11-09：订阅/播客/QTFM）——菜单值列与二级行共用，宽度友好 */
    static const char *NAMES[NSRC_N] = {"\xe8\xae\xa2\xe9\x98\x85" /* 订阅 */
                                        ,
                                        "\xe6\x92\xad\xe5\xae\xa2" /* 播客 */
                                        ,
                                        "QTFM"};
    return netSrcValid(src) ? NAMES[src] : "";
}

/* 播客虚拟分类段判定（160..160+NRC_POD_FEED_MAX-1） */
static inline bool netSrcIsPodCat(int cat)
{
    return cat >= (int)NRC_POD_CAT && cat < (int)NRC_POD_CAT + NRC_POD_FEED_MAX;
}

/* QTFM 虚拟分类段判定（120..120+QTFM_CAT_N-1） */
static inline bool netSrcIsQtfmCat(int cat)
{
    return cat >= (int)NRC_QTFM_CAT && cat < (int)NRC_QTFM_CAT + QTFM_CAT_N;
}

/* 视图内分类数：RADIO=全部 ConfigStore 分类；PODCAST 由 NetRadio 层用 PodSub 计数
 * （本头保持零依赖，不引 PodSub）；QTFM=虚拟分类段数。isSub 参数保留兼容（不再使用）。 */
static inline int netSrcViewCount(uint8_t src, int realN, const bool *isSub)
{
    (void)isSub;
    if (src == NSRC_QTFM) return QTFM_CAT_N;
    if (src == NSRC_RADIO) return realN;
    return 0; /* NSRC_PODCAST：调用方另行处理 */
}

/* 视图 idx → 真实分类 idx；QTFM=虚拟类 120+i；RADIO=viewIdx；PODCAST 由 NetRadio 层处理 */
static inline int netSrcViewAt(uint8_t src, int realN, const bool *isSub, int viewIdx)
{
    (void)isSub;
    if (src == NSRC_QTFM)
        return (viewIdx >= 0 && viewIdx < QTFM_CAT_N) ? (int)NRC_QTFM_CAT + viewIdx : -1;
    if (src == NSRC_RADIO)
        return (viewIdx >= 0 && viewIdx < realN) ? viewIdx : -1;
    return -1; /* NSRC_PODCAST：调用方另行处理 */
}

/* UTF-8 安全截断（界面与双击改绑方案 §9.2；NetRadioUI 二级行文本用，三端共享）
 * 契约（互审 P1-6）：返回写入字节数（不含 NUL），恒 NUL 结尾；双重上限=min(maxChars 字符,
 * outSz-1 字节)；src/out 空或 outSz<=0 或 maxChars<=0 写空返回 0；绝不劈多字节
 * （按首字节判长整字推进，outSz 装不下整字或续字节断链即停在上一完整字符）。 */
static inline int netSrcUtf8Truncate(const char *src, char *out, int outSz, int maxChars)
{
    if (!out || outSz <= 0) return 0;
    out[0] = '\0';
    if (!src || maxChars <= 0) return 0;
    int used = 0, chars = 0;
    while (src[used] && chars < maxChars)
    {
        unsigned char c = (unsigned char)src[used];
        int len = (c < 0x80) ? 1 : (c < 0xE0) ? 2 : (c < 0xF0) ? 3 : 4;
        if (used + len > outSz - 1) break; /* outSz 双限：整个字符装不下即停 */
        int k = 1;
        for (; k < len; k++)
            if (((unsigned char)src[used + k] & 0xC0) != 0x80) break; /* 续字节断链：停在完整字符 */
        if (k < len) break;
        used += len;
        chars++;
    }
    for (int k = 0; k < used; k++) out[k] = src[k]; /* 拷贝正文（v1 漏拷=输出恒空，native 断言拦截） */
    out[used] = '\0';
    return used;
}

#ifdef __cplusplus
}
#endif
