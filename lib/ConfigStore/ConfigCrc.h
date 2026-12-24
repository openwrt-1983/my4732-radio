/**
 * @file ConfigCrc.h
 * @brief 配置存储 CRC（纯逻辑；docs/设备配置门户方案.md §3.2 十轮定稿）
 *
 * CRC-32：width=32 poly=0x04C11DB7 init=0xFFFFFFFF refin=true refout=true
 * xorout=0xFFFFFFFF（=zlib crc32）。标准测试向量 CRC-32("123456789")=0xCBF43926；
 * 自产向量期望值由 Python zlib 独立生成存档于 native 测试夹具（防固件与 native 共错）。
 * CRC-8：poly=0x07 init=0x00 refin=false refout=false xorout=0x00（NVS 小记录用）。
 */
#pragma once
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 增量 CRC-32（zlib 参数） */
static uint32_t configCrc32Update(uint32_t crc, const uint8_t *data, size_t len)
{
    crc = ~crc;
    for (size_t i = 0; i < len; i++)
    {
        crc ^= data[i];
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static uint32_t configCrc32(const uint8_t *data, size_t len)
{
    return configCrc32Update(0, data, len);
}

/* CRC-8（poly 0x07，无反射） */
static uint8_t configCrc8(const uint8_t *data, size_t len)
{
    uint8_t crc = 0;
    for (size_t i = 0; i < len; i++)
    {
        crc ^= data[i];
        for (int k = 0; k < 8; k++)
            crc = (uint8_t)((crc << 1) ^ ((crc & 0x80) ? 0x07 : 0x00));
    }
    return crc;
}

#ifdef __cplusplus
}
#endif
