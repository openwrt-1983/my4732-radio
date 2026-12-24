/**
 * @file OtaUrl.h
 * @brief OTA base_url 校验权威纯函数（docs/OTA与心跳上报方案.md 附录 P.3 单一真源）
 *
 * 两端同源：C 版（本文件，ota_set_base_url 内部调用——串口 'M' 与门户 /api/ota/cfg
 * 自动同规则）+ JS 版 otaUrlClean（gen_prov_page.py PURE_JS 块，check.js 回归）。
 * 用例同名对齐：test/test_ota_logic（C）与 sim/portal/check.js（JS）各 17 条。
 * 纯 ASCII/无平台依赖（native 可测）；err 文案两语言同字符串（sendErr 手拼 JSON 无转义，
 * 文案禁含引号/反斜杠）。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* 校验原因码（err 文案单一来源；hOtaSet 按 reason 取表，JS 同字符串） */
enum OtaUrlReason : int
{
    OTA_URL_OK = 0,        /* 合法（含清除语义） */
    OTA_URL_OK_CLEAR = 1,  /* 合法=清空（trim 后空串；语义=关闭 OTA+在线目录） */
    OTA_URL_OK_WARN = 2,   /* 合法但尾部斜杠（warn 提示不强改） */
    OTA_URL_ERR_PREFIX = 3,  /* 协议需为小写 http:// 或 https:// */
    OTA_URL_ERR_CHARS = 4,   /* 仅允许可见 ASCII 字符 */
    OTA_URL_ERR_LEN = 5,     /* 长度超 96 字节 */
    OTA_URL_ERR_INTERNAL = 6 /* 输出缓冲不足（调用方 bug，不外发） */
};

/**
 * 校验并规范化 base_url。
 * @param in    原始输入（可含前后空格/制表符——仅这两种 trim）
 * @param out   规范化输出（trim 后原文；不 lowercase、不归一化斜杠）
 * @param cap   out 容量（须 ≥ OTA_URL_MAX+1）
 * @param reason 出参原因码（OtaUrlReason；可 NULL）
 * @return 合法 true（OK/CLEAR/WARN）；非法 false（ERR_*）
 */
bool otaUrlValidate(const char *in, char *out, size_t cap, int *reason);
