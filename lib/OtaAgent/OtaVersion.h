/**
 * @file OtaVersion.h
 * @brief OTA 版本号解析/比较纯函数（docs/OTA与心跳上报方案.md §3.2）
 *
 * 纯 ASCII、无任何平台依赖（native/sim/固件三处共用）；非法输入一律解析为 0.0.0，
 * 保证比较语义"永不误报有新版"。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct
{
    uint8_t major;
    uint8_t minor;
    uint8_t patch;
} OtaVersion;

/* "2.21.0" → {2,21,0}。要求三段 0~255、以数字开头；缺段/非法字符/超长 → false 且 *out={0,0,0} */
bool otaVersionParse(const char *s, OtaVersion *out);

/* a<b 返回负，相等 0，a>b 返回正 */
int otaVersionCompare(const OtaVersion *a, const OtaVersion *b);

/* remote 是否比 local 新（两端任一非法 → false，静默不升级） */
bool otaVersionNewer(const char *remote, const char *local);
