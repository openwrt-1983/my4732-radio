/**
 * @file rtsp_meta_merge.h
 * @brief METADATA 事件合并语义纯函数（§7.7.2 C3；互审 P1-9：放 AirPlay 库内中立头，
 *        不入 CastServiceLogic.h 防 AirPlay↔CastSvc 反向依赖环；native 单测直 include）
 *
 * 根因：iPhone 周期（1~2s）发 progress SET_PARAMETER（文本字段恒空），接收端若
 * 无条件覆盖缓存，周期事件把 DMAP/bplist 带来的标题冲空（真机「节目名称空白、
 * 进度条在」）。合并语义按 has_text/has_progress 来源标志分流：
 *  - has_text（新曲文本）：三串先清后填非空——切歌换名且不残留旧 artist/album；
 *  - has_progress：pos/dur 更新——进度周期喂进，DMAP-only 事件不清 dur；
 *  - 两标志皆空：忽略（纯 artwork 等无效事件，防「同一首歌内不消失」被误清）。
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" { /* 码审 P2-4：rtsp_events.h 的 C 函数声明须 C linkage（本头可能先于
               * AirPlay.cpp 的 extern "C" 块被 C++ TU 包含） */
#endif
#include "rtsp_events.h"
#ifdef __cplusplus
}
#endif

static inline void cast_meta_merge(char *title, char *artist, char *album,
                                   uint32_t *posSec, uint32_t *durSec,
                                   const rtsp_metadata_t *m)
{
    if (m->has_text)
    {
        title[0] = '\0';
        artist[0] = '\0';
        album[0] = '\0';
        if (m->title[0])
            snprintf(title, METADATA_STRING_MAX, "%s", m->title);
        if (m->artist[0])
            snprintf(artist, METADATA_STRING_MAX, "%s", m->artist);
        if (m->album[0])
            snprintf(album, METADATA_STRING_MAX, "%s", m->album);
    }
    if (m->has_progress)
    {
        *posSec = m->position_secs;
        /* §7.9 码审 P1-3：时长仅在事件真携带时更新——iOS 26 周期 bplist 只带
         * elapsed（duration_secs=0），无条件写=已知时长被逐帧清零（进度条总长归 0） */
        if (m->has_duration)
            *durSec = m->duration_secs;
    }
}
