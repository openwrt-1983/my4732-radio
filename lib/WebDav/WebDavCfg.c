/*
 * WebDavCfg.c — wd_cfg_clean 四字段配置校验+归一（权威 C 版；JS 镜像 pure.js wdCfgClean）
 *
 * 规则与顺序见 WebDavCfg.h（docs/WebDAV订阅播放方案.md §9.3 v2.1）。
 */
#include "WebDavCfg.h"
#include <string.h>

static bool visAscii(const char *s)
{
    for (; *s; ++s)
        if ((unsigned char)*s < 0x21 || (unsigned char)*s > 0x7E)
            return false;
    return true;
}

static bool hasCtlOrColon(const char *s)
{
    for (; *s; ++s)
    {
        unsigned char c = (unsigned char)*s;
        if (c < 0x20 || c == 0x7F || c == ':')
            return true;
    }
    return false;
}

/* UTF-8 逐字节合法性（首/续位结构；不含过严的码点区间检查——NAS 目录名只需结构合法） */
static bool utf8Ok(const char *s)
{
    while (*s)
    {
        unsigned char c = (unsigned char)*s++;
        int cont = 0;
        if (c < 0x80)
            continue;
        if ((c & 0xE0) == 0xC0) cont = 1;
        else if ((c & 0xF0) == 0xE0) cont = 2;
        else if ((c & 0xF8) == 0xF0) cont = 3;
        else return false;
        while (cont--)
        {
            if ((*s & 0xC0) != 0x80)
                return false;
            ++s;
        }
    }
    return true;
}

static void trimCopy(const char *in, char *out, size_t cap)
{
    size_t b = 0, e, n;
    if (!in)
    {
        out[0] = 0;
        return;
    }
    n = strlen(in);
    while (b < n && (in[b] == ' ' || in[b] == '\t'))
        ++b;
    e = n;
    while (e > b && (in[e - 1] == ' ' || in[e - 1] == '\t'))
        --e;
    if (e - b >= cap)
        e = b + cap - 1;
    memcpy(out, in + b, e - b);
    out[e - b] = 0;
}

int wd_cfg_clean(const char *inUrl, const char *inUser, const char *inPwd,
                 const char *inDir, bool clrPwd, WdCfgOut *o)
{
    char url[WDAV_CFG_URL_CAP], user[WDAV_CFG_USER_CAP];
    char pwd[WDAV_CFG_PWD_CAP], dir[WDAV_CFG_DIR_CAP];

    bool urlClear = false;

    if (!o)
        return WDCFG_E_INTERNAL;

    /* ---- url ---- */
    trimCopy(inUrl, url, sizeof(url));
    urlClear = (inUrl != NULL && url[0] == 0);
    if (url[0])
    {
        const char *rest;
        size_t hl;
        if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0)
            return WDCFG_E_URL_PREFIX;
        rest = url + (url[4] == ':' ? 7 : 8);
        hl = strcspn(rest, "/");
        if (hl == 0)
            return WDCFG_E_URL_HOST;
        /* 2026-11-19：允许路径（WebDAV 可挂在 /dav、/webdav 等子路径）；
         * 仍禁查询/锚/userinfo/百分号（防与 href 编码叠加），并禁 " \（RFC 3986 非法） */
        if (strpbrk(rest, "@?#%\"\\"))
            return WDCFG_E_URL_PATH;
        if (!visAscii(url))
            return WDCFG_E_URL_ASCII;
        /* path 归一：压缩连续 '/'、补尾 '/'（scheme 的 "://" 在 rest 之前，不受影响） */
        {
            char path[WDAV_CFG_URL_CAP];
            size_t po = 0;
            const char *q = rest + hl;
            if (*q == 0)
            {
                path[po++] = '/';
            }
            else
            {
                while (*q)
                {
                    if (*q == '/')
                    {
                        if (po + 1 >= sizeof(path))
                            return WDCFG_E_URL_LEN;
                        path[po++] = '/';
                        while (q[1] == '/')
                            ++q;
                    }
                    else
                    {
                        if (po + 1 >= sizeof(path))
                            return WDCFG_E_URL_LEN;
                        path[po++] = *q;
                    }
                    ++q;
                }
                if (path[po - 1] != '/')
                {
                    if (po + 1 >= sizeof(path))
                        return WDCFG_E_URL_LEN;
                    path[po++] = '/';
                }
            }
            path[po] = 0;
            {
                size_t base = (size_t)(rest - url) + hl;
                if (base + po > 128)
                    return WDCFG_E_URL_LEN;
                memcpy(url + base, path, po + 1);
            }
        }
    }

    /* ---- user ---- */
    trimCopy(inUser, user, sizeof(user));
    if (user[0])
    {
        if (hasCtlOrColon(user))
            return WDCFG_E_USER_CHARS;
        if (strlen(user) > 63)
            return WDCFG_E_USER_LEN;
    }

    /* ---- pwd ---- */
    trimCopy(inPwd, pwd, sizeof(pwd));
    if (pwd[0])
    {
        if (strlen(pwd) > 63)
            return WDCFG_E_PWD_LEN;
    }
    else if (inPwd != NULL && !clrPwd && !urlClear)
    {
        /* N-6：显式发 pwd:"" 且无 clrPwd、非 url 清空 → 语义二义拒收。
         * inPwd==NULL（字段未出现）不触发=不动该键。 */
        return WDCFG_E_PWD_EMPTY;
    }
    if (clrPwd)
    {
        user[0] = 0;
        pwd[0] = 0;
    }

    /* ---- dir ---- */
    trimCopy(inDir, dir, sizeof(dir));
    if (dir[0])
    {
        char clean[WDAV_CFG_DIR_CAP];
        size_t i = 0, o = 0;
        if (!utf8Ok(dir))
            return WDCFG_E_DIR_UTF8;
        /* 补头 '/' */
        if (dir[0] != '/')
        {
            clean[o++] = '/';
        }
        /* 压缩连续 '/' 并透传 */
        while (dir[i])
        {
            if (dir[i] == '/')
            {
                clean[o++] = '/';
                while (dir[i] == '/')
                    ++i;
            }
            else
            {
                clean[o++] = dir[i++];
            }
        }
        clean[o] = 0;
        /* 补尾 '/' */
        if (o > 1 && clean[o - 1] != '/')
        {
            clean[o++] = '/';
            clean[o] = 0;
        }
        if (strlen(clean) > 128)
            return WDCFG_E_DIR_LEN;
        strcpy(dir, clean);
    }

    /* url 清空 = 四字段全清（P1-12 钉死：防幽灵凭据复用） */
    if (urlClear)
    {
        user[0] = 0;
        pwd[0] = 0;
        dir[0] = 0;
    }

    /* 全过：一次写出 */
    strcpy(o->url, url);
    strcpy(o->user, user);
    strcpy(o->pwd, pwd);
    strcpy(o->dir, dir);
    return WDCFG_OK;
}
