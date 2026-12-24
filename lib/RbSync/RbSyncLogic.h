/* 在线电台目录同步纯逻辑（docs/闹钟SSB与在线电台目录方案.md §3.3）——无依赖，native 可测。
 * NAS 产物逐条过滤：name UTF-8 合法 ≤48B（CFG_NAME_MAX）、url http(s):// 前缀 ≤160B
 * （CFG_URL_MAX）。互审 P1-7：设备端逐条自检把"整类拒绝"降级为"部分导入"。 */
#pragma once
#include <stdint.h>
#include <stddef.h>

#define RB_NAME_MAX 48 /* 对齐 CFG_NAME_MAX */
#define RB_URL_MAX 160 /* 对齐 CFG_URL_MAX */

/* 台名校验：合法 UTF-8 且 ≤48 字节；nameBytesOut 返回截断后安全长度（可 NULL）。
 * 截断策略：按 UTF-8 码点边界回退（NAS 侧同样约定，双保险）。 */
bool rbValidName(const char *s, int *nameBytesOut);

/* URL 校验：http:// 或 https:// 前缀（小写敏感即可，Radio Browser 产物恒小写）且 ≤160B */
bool rbValidUrl(const char *s);

/* UTF-8 码点边界截断：把 s 截到 capBytes 内（不切多字节序列，尾续字节丢弃）。
 * 返回截断后字节数。s 非法 UTF-8 时尽力而为（遇坏字节即停）。 */
int rbTruncateUtf8(const char *s, int capBytes);

/* ===== 目录源解析（docs/OTA与心跳上报方案.md 附录 P v3 解耦） =====
 * 生效目录源 = 显式 dirurl 优先；空则回落 OTA base（兼容老部署——两码事，回落仅为平滑）。
 * 返回：0=双空无源；1=跟随 OTA；2=显式 dirurl。out 收生效源（任一非空入参），cap 不足裁剪。 */
int rbResolveDirUrl(const char *dirurl, const char *otabase, char *out, size_t cap);
