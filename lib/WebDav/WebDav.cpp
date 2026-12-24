/* WebDav.cpp — WebDAV 客户端纯逻辑层实现（详见 WebDav.h）
 *
 * XML 扫描器：手写标签状态机（不引 XML 库——设备端只需 href/getcontentlength/
 * collection/response 四类信息，流式扫描 + 8KB 缓冲防超长标签）。
 * 2026-11-19 OpenWrt 兼容批：命名空间无关（local name 匹配，任意前缀），
 * 并新增 cfgUrl 拆解 / href 归一（RFC 4918：href 是服务器根相对路径或绝对 URI）。
 */
#include "WebDav.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <strings.h>

/* ---------------- URL 编解码 ---------------- */

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

size_t webdav_url_encode_path(const char *utf8, char *out, size_t cap)
{
    if (!utf8 || !out || cap == 0)
        return 0;
    static const char *hex = "0123456789ABCDEF";
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)utf8; *p; ++p)
    {
        unsigned char c = *p;
        bool safe = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                    (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' ||
                    c == '~' || c == '/';
        if (safe)
        {
            if (o + 1 >= cap)
                return 0;
            out[o++] = (char)c;
        }
        else
        {
            if (o + 3 >= cap)
                return 0;
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 0xF];
        }
    }
    out[o] = '\0';
    return o;
}

size_t webdav_url_decode(const char *enc, char *out, size_t cap)
{
    if (!enc || !out || cap == 0)
        return 0;
    size_t o = 0;
    for (const char *p = enc; *p; ++p)
    {
        if (o + 1 >= cap)
            return 0; /* 放不下（UTF-8 序列完整性由调用方保证，此处按字节还原） */
        if (*p == '%' && hexval(p[1]) >= 0 && hexval(p[2]) >= 0)
        {
            out[o++] = (char)((hexval(p[1]) << 4) | hexval(p[2]));
            p += 2;
        }
        else
        {
            out[o++] = *p;
        }
    }
    out[o] = '\0';
    return o;
}

/* ---------------- 配置 URL 拆解 / href 归一（2026-11-19） ---------------- */

static size_t copy_n(char *out, size_t cap, const char *src, size_t n)
{
    if (!out || n + 1 > cap)
        return 0;
    memcpy(out, src, n);
    out[n] = 0;
    return n;
}

int webdav_cfg_split(const char *cfgUrl, char *origin, size_t originCap,
                     char *basePath, size_t basePathCap)
{
    if (!cfgUrl || !origin || !basePath || originCap == 0 || basePathCap == 0)
        return -1;
    const char *p = strstr(cfgUrl, "://");
    if (!p)
        return -1;
    const char *auth = p + 3;
    const char *slash = strchr(auth, '/');
    size_t ol = slash ? (size_t)(slash - cfgUrl) : strlen(cfgUrl);
    if (copy_n(origin, originCap, cfgUrl, ol) != ol)
        return -2;
    if (!slash)
    {
        if (copy_n(basePath, basePathCap, "/", 1) != 1)
            return -2;
        return 0;
    }
    /* basePath 归一：压缩连续 '/'、补尾 '/' */
    size_t o = 0;
    for (const char *q = slash; *q; ++q)
    {
        if (*q == '/')
        {
            if (o + 1 >= basePathCap)
                return -2;
            basePath[o++] = '/';
            while (q[1] == '/')
                ++q;
        }
        else
        {
            if (o + 1 >= basePathCap)
                return -2;
            basePath[o++] = *q;
        }
    }
    if (basePath[o - 1] != '/')
    {
        if (o + 1 >= basePathCap)
            return -2;
        basePath[o++] = '/';
    }
    basePath[o] = 0;
    return 0;
}

size_t webdav_href_to_rel(const char *basePath, const char *href,
                          char *out, size_t cap)
{
    if (!basePath || !href || !out || cap == 0)
        return 0;
    const char *p = href;

    /* ① 绝对 URI → 取 path 段（scheme 大小写不敏感） */
    if (strncasecmp(p, "http://", 7) == 0 || strncasecmp(p, "https://", 8) == 0)
    {
        const char *a = p + (strncasecmp(p, "https://", 8) == 0 ? 8 : 7);
        const char *sl = strchr(a, '/');
        p = sl ? sl : "/";
    }

    /* ② 段级剥 basePath（"/" 根挂载不剥） */
    size_t bl = strlen(basePath);
    if (!(bl == 1 && basePath[0] == '/'))
    {
        size_t pl = strlen(p);
        if (strncmp(p, basePath, bl) == 0)
            p += bl - 1; /* 指向 basePath 末尾 '/'，保留剩余段的 '/'
                          * （href="/dav/x" + base="/dav/" → "/x"） */
        else if (pl == bl - 1 && strncmp(p, basePath, bl - 1) == 0)
            p = "/"; /* href 恰等挂载根（"/dav" vs "/dav/"） */
        /* 其余（/davish/x 等）不剥：段级比较，防前缀误伤 */
    }

    /* ③ 补前导 '/'（直接写 out，免 2KB 栈临时） */
    size_t tl = strlen(p);
    size_t need = tl + ((p[0] == '/') ? 0 : 1);
    if (need + 1 > cap)
        return 0;
    if (p[0] == '/')
    {
        memcpy(out, p, tl + 1);
    }
    else
    {
        out[0] = '/';
        memcpy(out + 1, p, tl + 1);
    }
    return need;
}

size_t webdav_rel_to_reqpath(const char *basePath, const char *rel,
                             char *out, size_t cap)
{
    if (!basePath || !rel || !out || cap == 0)
        return 0;
    size_t bl = strlen(basePath), rl = strlen(rel), o = 0;
    for (size_t i = 0; i < bl; ++i)
    {
        if (o + 1 >= cap)
            return 0;
        out[o++] = basePath[i];
    }
    size_t start = 0;
    if (rl && rel[0] == '/' && o && out[o - 1] == '/')
        start = 1; /* 单斜杠连接：basePath 尾 '/' + rel 头 '/' 只留一个 */
    for (size_t i = start; i < rl; ++i)
    {
        if (o + 1 >= cap)
            return 0;
        out[o++] = rel[i];
    }
    out[o] = 0;
    return o;
}

/* ---------------- PROPFIND XML 流式扫描器（命名空间无关） ---------------- */

struct WebDavScanner
{
    WebDavEntryCb cb;
    void *user;
    char buf[8192]; /* 半标签跨片段缓冲（8KB=单 response 防超长上限） */
    size_t len;
};

WebDavScanner *webdav_scanner_new(WebDavEntryCb cb, void *user)
{
    WebDavScanner *s = (WebDavScanner *)calloc(1, sizeof(*s));
    if (s)
    {
        s->cb = cb;
        s->user = user;
    }
    return s;
}

void webdav_scanner_free(WebDavScanner *s)
{
    free(s);
}

static bool name_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == ':';
}

static bool ws_char(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/* 解析 '<' 后的限定名 [prefix:]local；返回 local 起点/长度，after=名后位置 */
static bool parse_qname(const char *buf, size_t len, size_t j,
                        size_t *localStart, size_t *localLen, size_t *after)
{
    size_t start = j, colon = (size_t)-1;
    while (j < len && name_char(buf[j]))
    {
        if (buf[j] == ':')
            colon = j;
        ++j;
    }
    if (j == start)
        return false;
    size_t ls = (colon == (size_t)-1) ? start : colon + 1;
    *localStart = ls;
    *localLen = j - ls;
    *after = j;
    return *localLen > 0;
}

static bool local_is(const char *buf, size_t ls, size_t ll, const char *name)
{
    size_t nl = strlen(name);
    return ll == nl && strncasecmp(buf + ls, name, nl) == 0;
}

/* 找开标签 <[prefix:]response ...>；local name 后必须是 '>' '/' 或空白（防
 * <D:responsedescription> 误配）。返回 '<' 位置；未找到/-半包=(size_t)-1。 */
static size_t find_open_response(const char *buf, size_t from, size_t len)
{
    for (size_t i = from; i < len; ++i)
    {
        if (buf[i] != '<' || i + 1 >= len)
            continue;
        char c1 = buf[i + 1];
        if (c1 == '/' || c1 == '!' || c1 == '?')
            continue;
        size_t ls, ll, after;
        if (!parse_qname(buf, len, i + 1, &ls, &ll, &after))
            continue;
        if (!local_is(buf, ls, ll, "response"))
            continue;
        if (after >= len)
            return (size_t)-1; /* 半包 */
        char c = buf[after];
        if (c == '>' || c == '/' || ws_char(c))
            return i;
    }
    return (size_t)-1;
}

/* 找闭标签 </[prefix:]response>；返回 '<' 位置 */
static size_t find_close_response(const char *buf, size_t from, size_t len)
{
    for (size_t i = from; i + 2 < len; ++i)
    {
        if (buf[i] != '<' || buf[i + 1] != '/')
            continue;
        size_t ls, ll, after;
        if (!parse_qname(buf, len, i + 2, &ls, &ll, &after))
            continue;
        if (!local_is(buf, ls, ll, "response"))
            continue;
        size_t j = after;
        while (j < len && ws_char(buf[j]))
            ++j;
        if (j >= len)
            return (size_t)-1;
        if (buf[j] == '>')
            return i;
    }
    return (size_t)-1;
}

/* 找指定 local name 的闭标签 </[prefix:]name>；after=闭标签后位置 */
static size_t find_close_local(const char *buf, size_t from, size_t len,
                               const char *name, size_t *after)
{
    for (size_t i = from; i + 2 < len; ++i)
    {
        if (buf[i] != '<' || buf[i + 1] != '/')
            continue;
        size_t ls, ll, a;
        if (!parse_qname(buf, len, i + 2, &ls, &ll, &a))
            continue;
        if (!local_is(buf, ls, ll, name))
            continue;
        size_t j = a;
        while (j < len && ws_char(buf[j]))
            ++j;
        if (j >= len)
            return (size_t)-1;
        if (buf[j] == '>')
        {
            if (after)
                *after = j + 1;
            return i;
        }
    }
    return (size_t)-1;
}

/* 提取 <tag>text</tag> 的 text（含最小 XML 实体还原），写入 dst（截断安全） */
static void tag_text(const char *buf, size_t start, size_t end, char *dst, size_t cap)
{
    size_t o = 0;
    for (size_t i = start; i < end && o + 1 < cap; ++i)
    {
        char c = buf[i];
        if (c == '&')
        {
            if (end - i >= 5 && strncmp(&buf[i], "&amp;", 5) == 0)
            {
                dst[o++] = '&';
                i += 4;
                continue;
            }
            if (end - i >= 4 && strncmp(&buf[i], "&lt;", 4) == 0)
            {
                dst[o++] = '<';
                i += 3;
                continue;
            }
            if (end - i >= 4 && strncmp(&buf[i], "&gt;", 4) == 0)
            {
                dst[o++] = '>';
                i += 3;
                continue;
            }
            if (end - i >= 6 && strncmp(&buf[i], "&quot;", 6) == 0)
            {
                dst[o++] = '"';
                i += 5;
                continue;
            }
        }
        dst[o++] = c;
    }
    dst[o] = '\0';
}

/* 一个 <response>…</response> 完成：解析出 entry 并回调 */
static void emit_response(WebDavScanner *s, size_t start, size_t end)
{
    WebDavEntry e;
    memset(&e, 0, sizeof(e));

    size_t i = start;
    while (i < end)
    {
        if (s->buf[i] != '<')
        {
            ++i;
            continue;
        }
        size_t j = i + 1;
        bool closing = false;
        if (j < end && s->buf[j] == '/')
        {
            closing = true;
            ++j;
        }
        if (j < end && (s->buf[j] == '!' || s->buf[j] == '?'))
        {
            /* 注释/处理指令：跳到 '>' */
            while (j < end && s->buf[j] != '>')
                ++j;
            i = (j < end) ? j + 1 : end;
            continue;
        }
        size_t ls, ll, after;
        if (!parse_qname(s->buf, end, j, &ls, &ll, &after))
        {
            ++i;
            continue;
        }
        /* 跳属性到 '>'（引号态内 '>' 不算），识别自闭合 */
        size_t k = after;
        bool selfClose = false;
        while (k < end && s->buf[k] != '>')
        {
            char c = s->buf[k];
            if (c == '"' || c == '\'')
            {
                char q = c;
                ++k;
                while (k < end && s->buf[k] != q)
                    ++k;
                if (k < end)
                    ++k;
            }
            else if (c == '/' && k + 1 < end && s->buf[k + 1] == '>')
            {
                selfClose = true;
                k += 2;
                break;
            }
            else
            {
                ++k;
            }
        }
        if (k < end && s->buf[k] == '>')
            ++k;
        size_t next = k;

        if (local_is(s->buf, ls, ll, "collection"))
        {
            e.isDir = true;
            i = next;
            continue;
        }
        if (!closing && !selfClose)
        {
            if (local_is(s->buf, ls, ll, "href"))
            {
                size_t afterClose = 0;
                size_t cpos = find_close_local(s->buf, next, end, "href", &afterClose);
                if (cpos != (size_t)-1)
                {
                    char raw[WDAV_HREF_CAP];
                    tag_text(s->buf, next, cpos, raw, sizeof(raw));
                    webdav_url_decode(raw, e.href, sizeof(e.href));
                    i = afterClose;
                    continue;
                }
            }
            else if (local_is(s->buf, ls, ll, "getcontentlength"))
            {
                size_t afterClose = 0;
                size_t cpos = find_close_local(s->buf, next, end, "getcontentlength", &afterClose);
                if (cpos != (size_t)-1)
                {
                    char raw[24];
                    tag_text(s->buf, next, cpos, raw, sizeof(raw));
                    e.size = (uint32_t)strtoul(raw, NULL, 10);
                    i = afterClose;
                    continue;
                }
            }
        }
        i = next;
    }

    if (e.href[0])
    {
        size_t hl = strlen(e.href);
        if (hl > 0 && e.href[hl - 1] == '/')
            e.isDir = true;
        /* 显示名：最后一段（目录 href 带尾 '/'，先剥再取段） */
        char tmp[WDAV_HREF_CAP];
        snprintf(tmp, sizeof(tmp), "%s", e.href);
        size_t tl = strlen(tmp);
        if (tl > 1 && tmp[tl - 1] == '/')
            tmp[--tl] = 0;
        const char *last = strrchr(tmp, '/');
        snprintf(e.name, sizeof(e.name), "%s", last ? last + 1 : tmp);
        if (s->cb)
            s->cb(&e, s->user);
    }
}

void webdav_scanner_feed(WebDavScanner *s, const char *data, size_t len)
{
    if (!s || !data)
        return;
    while (len > 0)
    {
        size_t take = len;
        if (s->len + take > sizeof(s->buf))
            take = sizeof(s->buf) - s->len;
        if (take == 0)
        {
            /* 缓冲满且无完整 response（超长异常流）：丢半缓冲防死循环 */
            s->len /= 2;
            memmove(s->buf, s->buf + s->len, s->len);
            continue;
        }
        memcpy(s->buf + s->len, data, take);
        s->len += take;
        data += take;
        len -= take;

        /* 完整 response 逐个产出 */
        size_t scan = 0;
        for (;;)
        {
            size_t open = find_open_response(s->buf, scan, s->len);
            if (open == (size_t)-1)
                break;
            size_t close = find_close_response(s->buf, open, s->len);
            if (close == (size_t)-1)
                break; /* 半包：等更多数据 */
            emit_response(s, open, close);
            scan = close + 1;
        }

        /* 保留未完成尾部 */
        if (scan > 0)
        {
            memmove(s->buf, s->buf + scan, s->len - scan);
            s->len -= scan;
        }
    }
}

/* ---------------- HTTP 响应头解析 ---------------- */

int webdav_parse_response_head(const char *head, size_t len, long *content_length)
{
    if (content_length)
        *content_length = -1;
    if (!head || len < 12)
        return 0;
    /* 状态行：HTTP/1.x NNN */
    if (strncmp(head, "HTTP/", 5) != 0)
        return 0;
    int code = atoi(head + 9);
    /* Content-Length */
    static const char cl[] = "content-length:";
    for (size_t i = 0; i + sizeof(cl) <= len; ++i)
    {
        if (strncasecmp(head + i, cl, sizeof(cl) - 1) == 0)
        {
            size_t j = i + sizeof(cl) - 1;
            while (j < len && (head[j] == ' ' || head[j] == '\t'))
                ++j;
            if (content_length)
                *content_length = strtol(head + j, NULL, 10);
            break;
        }
    }
    return code;
}

int webdav_find_head_end(const char *buf, size_t len, size_t *headLen)
{
    if (!buf || !headLen)
        return 0;
    for (size_t i = 0; i + 1 < len; ++i)
    {
        if (buf[i] == '\r' && i + 3 < len && buf[i + 1] == '\n' &&
            buf[i + 2] == '\r' && buf[i + 3] == '\n')
        {
            *headLen = i + 4;
            return 1;
        }
        if (buf[i] == '\n' && buf[i + 1] == '\n')
        {
            *headLen = i + 2;
            return 1;
        }
    }
    return 0;
}

/* 头字段值：返回 value 起点（去前导空白），vlen 为到行尾长度 */
static bool head_field(const char *head, size_t len, const char *key,
                       size_t *vpos, size_t *vlen)
{
    size_t kl = strlen(key);
    size_t line = 0;
    while (line < len)
    {
        size_t eol = line;
        while (eol < len && head[eol] != '\r' && head[eol] != '\n')
            ++eol;
        if (eol - line >= kl && strncasecmp(head + line, key, kl) == 0)
        {
            size_t j = line + kl;
            while (j < eol && (head[j] == ' ' || head[j] == '\t'))
                ++j;
            *vpos = j;
            *vlen = eol - j;
            return true;
        }
        while (eol < len && (head[eol] == '\r' || head[eol] == '\n'))
            ++eol;
        line = eol;
    }
    return false;
}

int webdav_auth_scheme(const char *head, size_t len, char *out, size_t cap)
{
    size_t vp = 0, vl = 0;
    if (out && cap)
        out[0] = 0;
    if (!head || !head_field(head, len, "www-authenticate:", &vp, &vl) || vl == 0)
        return 0;
    size_t sl = 0;
    while (sl < vl && !ws_char(head[vp + sl]) && head[vp + sl] != ',')
        ++sl;
    if (out && cap)
        copy_n(out, cap, head + vp, sl);
    if (sl == 5 && strncasecmp(head + vp, "basic", 5) == 0)
        return 1;
    if (sl == 6 && strncasecmp(head + vp, "digest", 6) == 0)
        return 2;
    return 3;
}

int webdav_content_encoding(const char *head, size_t len, char *out, size_t cap)
{
    size_t vp = 0, vl = 0;
    if (out && cap)
        out[0] = 0;
    if (!head || !head_field(head, len, "content-encoding:", &vp, &vl) || vl == 0)
        return 0;
    if (out && cap)
        copy_n(out, cap, head + vp, vl);
    if (vl == 8 && strncasecmp(head + vp, "identity", 8) == 0)
        return 0;
    return 1;
}

size_t webdav_range_header(long start, char *out, size_t cap)
{
    return (size_t)snprintf(out, cap, "bytes=%ld-", start);
}

/* ---------------- chunked 传输解码 ----------------
 * 2026-11-11 真机根因（WebDAV 播放全挂取证）：Synology PROPFIND 回
 * Transfer-Encoding: chunked，原实现只认 Content-Length、把块头原样喂给 XML
 * 扫描器——某条 href 恰好跨 8KB 块界时，文本变成 "\r\n1f40\r\n/home/..."，
 * 播放 URL 出现 %0D%0A1f40%0D%0A 前缀（404）。 */

int webdav_head_is_chunked(const char *head, size_t len)
{
    static const char key[] = "transfer-encoding:";
    const size_t kl = sizeof(key) - 1;
    if (!head || len < kl)
        return 0;
    size_t line = 0;
    while (line < len)
    {
        size_t eol = line;
        while (eol < len && head[eol] != '\r' && head[eol] != '\n')
            ++eol;
        /* 行首锚定：只认真正的 Transfer-Encoding 头，防 X-Transfer-Encoding
         * 之类前缀命中；同块头可能有多条，命中非 chunked 继续看后续行 */
        if (eol - line >= kl && strncasecmp(head + line, key, kl) == 0)
        {
            for (size_t k = line + kl; k + 7 <= eol; ++k)
                if (strncasecmp(head + k, "chunked", 7) == 0)
                    return 1;
        }
        while (eol < len && (head[eol] == '\r' || head[eol] == '\n'))
            ++eol;
        line = eol;
    }
    return 0;
}

size_t webdav_dechunk_inplace(char *body, size_t len)
{
    if (!body || len == 0)
        return 0;
    size_t in = 0, out = 0;
    for (;;)
    {
        /* 块头前的 CRLF（上一块尾）与空行 */
        while (in < len && (body[in] == '\r' || body[in] == '\n'))
            ++in;
        if (in >= len)
            break;
        size_t sz = 0;
        int digits = 0;
        for (;;)
        {
            if (in >= len)
                break;
            int c = hexval(body[in]);
            if (c < 0)
                break;
            if (sz > ((size_t)-1) >> 4)
                return out; /* 异常长度：保已解部分 */
            sz = (sz << 4) | (size_t)c;
            ++in;
            ++digits;
        }
        if (!digits)
            break; /* 非 chunked 体误调/流结束 */
        while (in < len && body[in] != '\n') /* 跳块扩展与 CR */
            ++in;
        if (in < len)
            ++in;
        if (sz == 0)
            break; /* 末块 */
        if (sz > len - in)
            sz = len - in; /* 截断响应：去多少算多少 */
        if (out != in && sz)
            memmove(body + out, body + in, sz);
        out += sz;
        in += sz;
    }
    return out;
}
