/**
 * @file OtaNotes.h
 * @brief OTA 更新说明（notes）解析纯函数（附录 R v2；无 Arduino 依赖，native 可测）
 *
 * 双形态输入（平台下发字符串多行 / 兼容数组逐条由调用方拼好传入）统一拆行：
 * 每条 ≤48B 且按 UTF-8 前导字节边界截断（不劈多字节序列）；控制字符（<0x20 与 0x7F，
 * 换行作为分隔符消费）替换为空格；最多 maxN 条，超出忽略（显示层钳 4 条，协议留 6）。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define OTA_NOTE_MAX 48 /* 单条字节上限（设置页一行宽） */
#define OTA_NOTES_MAX 6 /* 协议上限（显示层钳 4） */

/**
 * 把 notes 原文（字符串多行形态：\n 或 \r\n 分隔）拆为最多 maxN 条。
 * @param src    原文（可含 \r\n；单条内控制字符替换为空格）
 * @param out    输出条目（每条 OTA_NOTE_MAX+1 容量含尾零；调用方分配）
 * @param maxN   out 条目数上限（≤OTA_NOTES_MAX）
 * @return 实际条目数（空原文/全空行=0）
 */
uint8_t otaNotesSplit(const char *src, char out[][OTA_NOTE_MAX + 1], uint8_t maxN);
