/**
 * @file PodSubPreLogic.h
 * @brief 预解析清单（prepared.txt）文本行解析纯函数（订阅网站解析下发方案 §4.2，
 *        2.26.49 B 方案）。仅依赖 <string.h>/<stdlib.h>，native 可测
 *        （test/test_podsub_pre）。
 *
 * == 文本协议（服务端 OTA-Manager 单点产出，设备零转换搬运入库）==
 *
 *   #PODPREP 1
 *   #F <feed 标题>
 *   E <播放URL>\t<集标题>\t<时长秒>
 *   #F <feed 标题 2>
 *   E ...
 *
 * 规则：
 *  - 行以 \n 分隔、行尾 \r 剥离；空行与其它 # 行（保留字/注释）忽略；
 *  - 首个非忽略行必须是 `#PODPREP 1`（magic+版本），否则整文件判格式无效；
 *  - `#F ` 开新 feed（标题=行剩余部分，去首尾空白、UTF-8 截断）；标题可空；
 *  - `E ` 为当前 feed 一集：制表符分列 url/标题/时长；url 必须 http(s):// 起、
 *    可见 ASCII、≤urlCap-1 字节；标题非空；时长十进制秒（可省，缺省 0）；
 *    列缺失/URL 非法 → 该行跳过（计入 skipped，不致命）；
 *  - 服务端保证 url/标题内不含 \t \r \n（产出前已清洗）；设备端防御性再截。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PODPRE_MAGIC "#PODPREP"
#define PODPRE_VER 1

typedef enum
{
    POD_PRE_LINE_IGNORE = 0, /* 空行/其它 # 行 */
    POD_PRE_LINE_MAGIC,      /* #PODPREP */
    POD_PRE_LINE_FEED,       /* #F */
    POD_PRE_LINE_EP          /* E */
} PodPreLineType;

/* UTF-8 安全截断长度：src 取 srcLen 字节、目标容量 capBytes 时可保留的字节数。
 * 超容量时从 capBytes-1 处回退：源边界字节是续字节（10xxxxxx）→ 一路退到
 * lead 字节（该字符不完整，连同 lead 一并丢弃）；边界字节是完整字符起点
 * （lead/ASCII/NUL）→ 保留 capBytes-1 字节即整字对齐。 */
static inline size_t podpreClipLen(const char *src, size_t srcLen, size_t capBytes)
{
    if (capBytes == 0) return 0;
    if (srcLen < capBytes) return srcLen;
    size_t n = capBytes - 1;
    while (n && ((unsigned char)src[n] & 0xC0) == 0x80) n--;
    return n;
}

/* 行分类：入参为已剥离 \r 的单行（不带 \n） */
static inline PodPreLineType podpreClassify(const char *line)
{
    if (!line) return POD_PRE_LINE_IGNORE;
    if (line[0] == '#')
    {
        if (!strncmp(line, PODPRE_MAGIC, strlen(PODPRE_MAGIC)))
            return POD_PRE_LINE_MAGIC;
        if (line[1] == 'F' && (line[2] == ' ' || line[2] == 0))
            return POD_PRE_LINE_FEED;
        return POD_PRE_LINE_IGNORE;
    }
    if (line[0] == 'E' && (line[1] == ' ' || line[1] == '\t'))
        return POD_PRE_LINE_EP;
    return POD_PRE_LINE_IGNORE;
}

/* magic 行校验：`#PODPREP 1`（版本必须一致——设备只认自己认识的协议代） */
static inline bool podpreMagicOk(const char *line)
{
    if (podpreClassify(line) != POD_PRE_LINE_MAGIC) return false;
    const char *p = line + strlen(PODPRE_MAGIC);
    if (*p != ' ') return false;
    p++;
    char *end = NULL;
    long v = strtol(p, &end, 10);
    return v == PODPRE_VER && end && *end == 0;
}

static inline const char *podpreSkipBlank(const char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    return s;
}

static inline size_t podpreRTrimLen(const char *s, size_t n)
{
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
    return n;
}

/* 解析 `#F <标题>`：标题=行剩余（trim + UTF-8 截断到 cap-1）。标题允许为空
 * （返回 true、title[0]=0，导入侧用「订阅 N」兜底命名）。 */
static inline bool podpreParseFeed(const char *line, char *title, size_t cap)
{
    if (podpreClassify(line) != POD_PRE_LINE_FEED || !title || !cap) return false;
    const char *rest = (line[2] == ' ') ? line + 3 : line + 2;
    rest = podpreSkipBlank(rest);
    size_t n = podpreRTrimLen(rest, strlen(rest));
    /* 防御：服务端应已清洗制表符，残留则按分列边界截断（标题不含 \t 语义） */
    const char *tab = (const char *)memchr(rest, '\t', n);
    if (tab) n = (size_t)(tab - rest);
    n = podpreClipLen(rest, n, cap);
    memcpy(title, rest, n);
    title[n] = 0;
    return true;
}

/* URL 校验（设备端最小防线，服务端已先行清洗）：http(s):// 起、可见 ASCII
 * （0x21~0x7e）、长度 ≤ cap-1 */
static inline bool podpreUrlOk(const char *url, size_t cap)
{
    size_t n = strlen(url);
    if (n == 0 || n + 1 > cap) return false;
    if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) return false;
    for (size_t i = 0; i < n; i++)
    {
        unsigned char c = (unsigned char)url[i];
        if (c < 0x21 || c > 0x7e) return false;
    }
    return true;
}

/* 解析 `E <url>\t<标题>[\t<时长秒>]`：
 * 返回 true=可入库（url/title 已裁剪；duration 出参 0=缺省）；
 * 返回 false=格式/校验不过（调用方计入 skipped 继续，不致命）。
 * title 不允许空串：无标题集在列表页不可辨识（RSS 路径同口径）。 */
static inline bool podpreParseEp(const char *line, char *url, size_t urlCap,
                                 char *title, size_t titleCap, uint32_t *duration)
{
    if (podpreClassify(line) != POD_PRE_LINE_EP) return false;
    if (duration) *duration = 0;
    const char *p = line + 2; /* 跳过 "E "（classify 保证第二字符为空格或 \t） */
    p = podpreSkipBlank(p);

    /* 列 1：URL（至 \t） */
    const char *t1 = strchr(p, '\t');
    if (!t1) return false;
    size_t un = (size_t)(t1 - p);
    if (un >= urlCap) return false;
    memcpy(url, p, un);
    url[un] = 0;
    if (!podpreUrlOk(url, urlCap)) return false;

    /* 列 2：标题（至 \t 或行尾），UTF-8 整字截断 */
    const char *t2 = strchr(t1 + 1, '\t');
    size_t tn = podpreClipLen(t1 + 1, t2 ? (size_t)(t2 - (t1 + 1)) : strlen(t1 + 1), titleCap);
    memcpy(title, t1 + 1, tn);
    title[tn] = 0;
    if (!title[0]) return false;

    /* 列 3（可选）：时长秒 */
    if (t2)
    {
        const char *d = podpreSkipBlank(t2 + 1);
        if (*d)
        {
            char *end = NULL;
            unsigned long v = strtoul(d, &end, 10);
            if (end == d) return false; /* 非数字=格式坏 */
            if (duration) *duration = (v > 0xFFFFFFFFul) ? 0xFFFFFFFFul : (uint32_t)v;
        }
    }
    return true;
}

#ifdef __cplusplus
}
#endif
