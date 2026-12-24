/*
 * WebDavCfg.h — 门户「WebDav 播放」四字段配置校验（纯逻辑，三端同源）
 *
 * docs/WebDAV订阅播放方案.md §9.3（v2.1）。C 为权威版，JS 镜像在
 * tools/gen_prov_page.py 的 pure.js（wdCfgClean），用例同名双侧同步
 * （test_webdav native + sim/portal/check.js）。
 *
 * 规则要点（§9.3，顺序钉死）：
 *   url  trim→空=clear→小写 http(s)://+主机非空→允许路径（压缩连续'/'、补尾'/'；
 *        禁 ? # @ % " \）→可见 ASCII→≤128→存归一形（尾恒 '/'）
 *   user trim→空=无鉴权→禁控制字符与 ':'→≤63（缓冲 64）
 *   pwd  无字符集限制→≤63；空串仅允许 clrPwd 或 url 清空时出现
 *   dir  trim→空=根("")→补头'/'→压缩连续'/'→补尾'/'→UTF-8 合法→≤128
 *
 * 出参强制（N-7：不设"o=NULL 只校验"模式，防 P3.1 out=NULL 假通过复辙）。
 */
#ifndef WEBDAV_CFG_H
#define WEBDAV_CFG_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WDAV_CFG_URL_CAP    132   /* 归一 url 缓冲（128 + NUL + 余量） */
#define WDAV_CFG_USER_CAP   64    /* 用户名缓冲（63 + NUL） */
#define WDAV_CFG_PWD_CAP    64    /* 密码缓冲（63 + NUL） */
#define WDAV_CFG_DIR_CAP    129   /* 初始目录缓冲（128 + NUL） */

/* 错误码（<0；首错即返） */
#define WDCFG_OK             0
#define WDCFG_E_INTERNAL    -1   /* o=NULL 等编程错误 */
#define WDCFG_E_URL_PREFIX  -2   /* url 需小写 http:// 或 https:// */
#define WDCFG_E_URL_HOST    -3   /* url 主机为空 */
#define WDCFG_E_URL_PATH    -4   /* url 含查询/锚/userinfo/%/引号/反斜杠 */
#define WDCFG_E_URL_ASCII   -5   /* url 仅允许可见 ASCII */
#define WDCFG_E_URL_LEN     -6   /* url 超 128 字节 */
#define WDCFG_E_USER_CHARS  -7   /* user 含控制字符或 ':' */
#define WDCFG_E_USER_LEN    -8   /* user 超 63 字节 */
#define WDCFG_E_PWD_LEN     -9   /* pwd 超 63 字节 */
#define WDCFG_E_PWD_EMPTY   -10  /* pwd 空串但未带 clrPwd（语义二义拒收） */
#define WDCFG_E_DIR_UTF8    -11  /* dir 非法 UTF-8 */
#define WDCFG_E_DIR_LEN     -12  /* dir 超 128 字节 */

typedef struct WdCfgOut
{
    char url[WDAV_CFG_URL_CAP];
    char user[WDAV_CFG_USER_CAP];
    char pwd[WDAV_CFG_PWD_CAP];  /* clrPwd=true 时为空串 */
    char dir[WDAV_CFG_DIR_CAP];
} WdCfgOut;

/* 四字段校验+归一。in* 允许 NULL（=NULL 视为"字段未出现"=不动，抄空串进 o）。
 * clrPwd=true → o->user 与 o->pwd 均清空（N-6）。
 * 返回 WDCFG_OK / 负错误码；任何输入失败不写 o（防半成品）。 */
int wd_cfg_clean(const char *inUrl, const char *inUser, const char *inPwd,
                 const char *inDir, bool clrPwd, WdCfgOut *o);

#ifdef __cplusplus
}
#endif
#endif
