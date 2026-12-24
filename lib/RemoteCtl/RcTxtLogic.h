/**
 * @file RcTxtLogic.h
 * @brief RC 大文本上传 kind=4（预解析清单）纯逻辑核（订阅网站解析下发方案 §5.1，
 *        2.26.49）。header-only 无平台依赖（native 测试直接 include，
 *        对齐 RcCmdLogic.h 惯例）。
 *
 * 职责边界：只做「判据」，不做 I/O——
 *   - rcPreparedMagicOk：commit 前对临时文件头做协议代校验（拒收任意文本误导入
 *     mode 2——此前「清单格式无效」要到 importPrepared 才暴露，页面上传白等）；
 *   - rcTxtFreeMin：begin 前置空间预检判据（kind=4 要求 512KB 文件 + 1MB 首个
 *     slot 最坏体积余量；其余 kind 恒 0 不设门——历史行为不变）。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 设备文本协议代（与 lib/PodSub/PodSubPreLogic.h PODPRE_* 同源同值；
 * 此处独立声明避免 RC 层反向依赖 PodSub 纯头） */
#define RC_PREPARED_MAGIC "#PODPREP"
#define RC_PREPARED_VER 1

/* kind=4：上传文件头必须为 `#PODPREP 1`（允许 \n / \r\n 收尾；≥11B——恰 10B
 * 裸 magic 无行尾=无内容的空清单，commit 直接拒，与 importPrepared 集数门口径一致）。
 * head=临时文件首读内容（≥16B 最好，不足按实际 len 判）；len=实际读得字节数。 */
static inline bool rcPreparedMagicOk(const char *head, size_t len)
{
    if (!head || len < 11) /* "#PODPREP 1\n" 最短 11B */
        return false;
    if (memcmp(head, RC_PREPARED_MAGIC, strlen(RC_PREPARED_MAGIC)) != 0)
        return false;
    const char *p = head + strlen(RC_PREPARED_MAGIC);
    const char *end = head + len;
    if (p >= end || *p != ' ')
        return false;
    p++;
    if (p >= end || *p != (char)('0' + RC_PREPARED_VER))
        return false;
    p++;
    /* 行尾：\n 或 \r\n（len<11 已拒，此处必有内容跟在版本后） */
    if (*p == '\n')
        return true;
    if (*p == '\r' && p + 1 < end && p[1] == '\n')
        return true;
    return false;
}

/* begin 空间预检判据（字节）：kind=4 → preparedMax + slot 最坏余量 1MB（方案 §5.1
 * P0-B；importPrepared 两遍法里另有精确按需预检，此处是粗门=上传前就拒）。
 * 其余 kind 恒 0（不设门）。 */
static inline size_t rcTxtFreeMin(uint8_t kind, size_t preparedMax)
{
    if (kind == 4)
        return preparedMax + 1024u * 1024u;
    return 0;
}

#ifdef __cplusplus
}
#endif
