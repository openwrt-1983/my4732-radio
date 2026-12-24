/*
 * WebDav.h — WebDAV 客户端（浏览：PROPFIND Depth:1；播放 URL 构造）
 *
 * docs/WebDAV订阅播放方案.md M2。分层：
 *   - 纯逻辑层（native 可测）：URL percent-encode/decode、PROPFIND XML 流式扫描器、
 *     HTTP 响应头解析、Range 头构造
 *   - I/O 层（真机）：非阻塞 socket 短轮询（项目规范 §9a），配置 NVS 由门户写入
 *
 * 约定（方案 §3.1-vii）：URL percent-encoding 只编码非 unreserved 且非 '/'；
 * href 解码存 UTF-8；URL 513B / 路径 2048B 双上限；条目名 ≤128B；
 * 目录条目上限 256（截断时 UI 显式提示）。
 */
#ifndef WEBDAV_H
#define WEBDAV_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WDAV_URL_CAP        513   /* 服务器 URL 上限（含 NUL） */
#define WDAV_PATH_CAP       2048  /* 完整路径上限 */
#define WDAV_NAME_CAP       128   /* 单条目名 UTF-8 上限（含 NUL） */
#define WDAV_HREF_CAP       512   /* 单条目 href 上限（含 NUL） */
#define WDAV_MAX_ENTRIES    256   /* 目录条目上限（截断显式提示） */

/* 目录条目 */
typedef struct WebDavEntry
{
    char name[WDAV_NAME_CAP]; /* UTF-8 显示名（percent-decoded） */
    char href[WDAV_HREF_CAP]; /* percent-decoded 挂载点相对路径（"/" 或 "/三体/"；由
                               * webdav_href_to_rel 归一，播放 URL = origin+basePath+href） */
    uint32_t size;            /* 字节（目录=0） */
    bool isDir;
} WebDavEntry;

/* ---------------- URL 编解码（纯逻辑） ----------------
 * urlEncodePath：非 unreserved 且非 '/' 全编码（UTF-8 字节流 → %XX）；
 * 返回写出字节数（不含 NUL）；cap 不足返回 0（含 NUL 放不下）。
 * urlDecode：%XX → 字节；非法序列原样拷贝。 */
size_t webdav_url_encode_path(const char *utf8, char *out, size_t cap);
size_t webdav_url_decode(const char *enc, char *out, size_t cap);

/* ---------------- 配置 URL 拆解 / href 归一（2026-11-19 OpenWrt 兼容批） ----------------
 * RFC 4918：D:href 是「服务器根相对路径」或绝对 URI，不是 cfgUrl 的后缀。
 * 设备端以 basePath（cfgUrl 的路径部分）为挂载前缀，把 href 归一成「挂载点相对路径」。
 *
 * webdav_cfg_split：cfgUrl → origin（scheme://host[:port]）+ basePath
 *   （归一为 "/" 或 "/dav/"，压缩连续 '/'、补尾 '/'）。返回 0=成功，<0=失败。
 * webdav_href_to_rel：href（percent-decoded UTF-8）→ 挂载点相对路径（"/" 或 "/三体/"）：
 *   ① 绝对 URI（http/https，scheme 大小写不敏感）→ 取 path 段；
 *   ② path 以 basePath 段级起头 → 剥掉 basePath（basePath="/" 时不剥）；
 *   ③ 其余 → 原样补前导 '/'。
 *   返回长度；cap 不足返回 0（不写半成品）。
 * webdav_rel_to_reqpath：挂载点相对路径 → 请求路径（basePath + rel，单斜杠连接）。
 *   返回长度；cap 不足返回 0。 */
int webdav_cfg_split(const char *cfgUrl, char *origin, size_t originCap,
                     char *basePath, size_t basePathCap);
size_t webdav_href_to_rel(const char *basePath, const char *href,
                          char *out, size_t cap);
size_t webdav_rel_to_reqpath(const char *basePath, const char *rel,
                             char *out, size_t cap);

/* ---------------- PROPFIND XML 流式扫描器（纯逻辑） ----------------
 * 喂入响应体片段；每完成一个 <response> 产出一条 entry（回调）。
 * **命名空间无关**：按 local name 匹配 href/getcontentlength/collection/response，
 * 前缀任意（D:/d:/默认命名空间/其他）。跨片段保留半标签状态；href 自动 percent-decode。 */
typedef void (*WebDavEntryCb)(const WebDavEntry *e, void *user);

typedef struct WebDavScanner WebDavScanner;

WebDavScanner *webdav_scanner_new(WebDavEntryCb cb, void *user);
void webdav_scanner_free(WebDavScanner *s);
void webdav_scanner_feed(WebDavScanner *s, const char *data, size_t len);

/* ---------------- HTTP 响应头解析（纯逻辑） ----------------
 * 头部块（\r\n\r\n 前）扫描：返回状态码；出参 content_length（-1=未知/chunked）；
 * is_mpd 无关。头部块不完整返回 0。 */
int webdav_parse_response_head(const char *head, size_t len, long *content_length);

/* 头部块分隔符定位：兼容 "\r\n\r\n" 与 "\n\n"。
 * 返回 1=找到（*headLen=含分隔符的头部长度），0=未找到（半包）。 */
int webdav_find_head_end(const char *buf, size_t len, size_t *headLen);

/* 401 诊断：从 head 解析 WWW-Authenticate scheme。
 * 返回 1=basic，2=digest，3=其他（scheme 写 out），0=无该头。 */
int webdav_auth_scheme(const char *head, size_t len, char *out, size_t cap);

/* Content-Encoding 非 identity 判定：返回 1=有非 identity 编码（值写 out），0=无。 */
int webdav_content_encoding(const char *head, size_t len, char *out, size_t cap);

/* Transfer-Encoding: chunked 判定（head=头部块，len 到 \r\n\r\n 含）。
 * 返回 1=chunked。2026-11-11 真机根因：Synology PROPFIND 回 chunked，未去分块
 * 时 "\r\n1f40\r\n" 会落进某个 <D:href> 文本 → 播放 URL 出现 %0D%0A1f40。 */
int webdav_head_is_chunked(const char *head, size_t len);

/* body 原地去分块（仅 chunked 时调用）：压掉 "<hex>[;ext]\r\n" 与块尾 CRLF，
 * 返回去壳后长度，不补 NUL（调用方负责）。**调用方必须先判头**——非 chunked
 * 体若恰以十六进制字符开头（如 "dead..."）会被误当块头解析并返回 0。 */
size_t webdav_dechunk_inplace(char *body, size_t len);

/* Range 头构造（断点续播）：bytes=<start>- */
size_t webdav_range_header(long start, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
#endif
