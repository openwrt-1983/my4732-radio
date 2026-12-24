/**
 * @file RcCmdLogic.h
 * @brief 远程控制纯逻辑核（docs/远程控制方案.md §4/§5）：HTTP 请求头解析、Origin
 *        白名单、扁平 JSON 参数解析/校验、JSON 字符串转义。header-only 无平台依赖
 *        （native 测试直接 include，对齐 SleepTimerLogic.h 惯例）。
 *
 * 设计要点（互审二轮收口）：
 *   - 头解析硬化：Transfer-Encoding 一律 411、重复/非数字 Content-Length 400、
 *     Expect: 100-continue 记标记由服务层 417、Content-Length>RC_BODY_MAX 413（读体前拒）；
 *   - X-RC 校验位只记「在/不在」，OPTIONS 豁免由服务层裁决（预检不带自定义头）；
 *   - Origin 白名单仅认 IPv4 字面量（127/8 + RFC1918）；"null" 与域名首版一律拒。
 */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* 纯逻辑 header-only（C++ 内部链接；设备侧 RemoteCtl/RcHttp 与 native 测试同源） */

/* ===== 常量（方案 §4/§5；禁魔法数字铁律唯一来源）===== */
#define RC_HTTP_PORT        8123  /* 现役监听 80(会话)/49152/7000 之外；避开 8080 常见代理口 */
#define RC_BODY_MAX         2048  /* 请求体上限（header 阶段拒，读体前断开）。
                                       * 2.26.49 B 方案 512→2048：kind=4 chunk 单块
                                       * b64 1400B + JSON 外壳（s_body 走 PSRAM 堆，+1.5KB） */
#define RC_HDR_MAX          2048  /* 请求头缓冲（容浏览器完整头集 UA/Sec-Fetch-* 等） */
#define RC_RESP_MAX         8192  /* 响应/组装合一缓冲（netstations 48 条/页预算） */
#define RC_WRITE_GAP_MS     500   /* 写接口全局限流（apiWriteGuard 同款） */
#define RC_WRITE_GAP_FAST_MS 300  /* 播放控制类快速档（2026-11-17 提速批：连点不报错） */
#define RC_REQ_DEADLINE_MS  3000  /* 请求总 deadline（慢速滴注收敛） */
#define RC_SEND_DEADLINE_MS 5000  /* 响应发送期 stall 兜底（播放态 lwip pbuf 饿死窗口
                                   * EAGAIN 永续实锤：wd/ls 24 条 ~3.5KB 挂死、单客户端槽
                                   * 被占死——2026-11-14 真机；推不动 5s=弃连接重试自愈 */
#define RC_EXEC_TICK_MS     100   /* 执行器 lv_timer 节拍（2026-11-17 提速批 200→100：
                                   * 播放类操作起手快 ~100ms；tries 按拍计、三拍确认=300ms 仍 > 切页动画 250ms） */
#define RC_EXEC_MAX_RETRY   3     /* 切页确认重试拍数（3×200=600ms > 250ms 动画） */
#define RC_LOCAL_INPUT_MS   300   /* 本地输入保护窗（2026-11-17 提速批 500→300：远程操作遇
                                   * 设备本地输入时延后时间减半，防误抢操作的保护语义不变） */
#define RC_NET_PAGE_N       12    /* netstations 每页条数：播放态 pbuf 饿死窗口 ~1.2KB 稳
                                   * （24 条 ~2KB 在网收出声时 6s 超时——2026-11-15 用户
                                   * 「网收节目清单查不出来」实锤；原口径为 2026-11-03 非播放态实测） */
#define RC_WD_PAGE_N        8     /* wd/ls 每页条数（真机 2.26.17 实锤：播放态 lwip pbuf 饿死
                                   * 窗口 ~2.3KB 响应即挂死、9 条 ~1.3KB 实测稳——净曲名页
                                   * 比 netstations 台名页重；8 条 ~1.1KB 留余量。57 集=8 页） */

/* ===== 大文本分块协议（IA 重构 §5；订阅/播客本地副本编辑；2.26.49 B 方案扩容）=====
 * 2.26.49：384→1440（kind=4 预解析清单提速——512KB ≈ 366 块 × 1050B 原文 ≈
 * 24s LAN@50ms 节流；旧 384 档 512KB 要 24 分钟不可用）。既有 kind=0..3 页面
 * 分块尺寸不受影响（页面按自身块长分块，上限只放宽不收紧）。 */
#define RC_TXT_CHUNK_MAX    1440  /* chunk data 的 base64 载荷上限（解码后 1080B 原文；
                                       * 页面块=1050B 原文→1400B b64+JSON 外壳 <2048） */
#define RC_TXT_EXPORT_MAX   1536  /* export 单块原文上限（≈1.5KB——播放态 pbuf 饿死窗口
                                   * ~2.3KB 实锤留余量；b64 后 ≈2KB < RC_RESP_MAX） */
#define RC_TXT_CHUNK_GAP_MS 50    /* chunk 独立节流（豁免 500ms 全局写门：协议化传输） */
#define RC_PRESET_N         60    /* FM 波段预置台容量（API 0 基，内部 1 基） */
#define RC_SLEEP_MAX_MIN    180   /* 睡眠定时上限（面板档位 60/120/180） */
#define RC_ORIGIN_MAX       72    /* Origin 头缓冲（scheme://ipv4:port 最坏 ~40B） */
#define RC_PATH_MAX         48    /* 请求路径缓冲 */
#define RC_QUERY_MAX        64    /* 查询串缓冲 */
#define RC_FAV_MAX          32    /* FavStore 容量镜像（列表端点边界） */
/* 契约端点数（方案 §4.2；RemoteCtl.cpp kKnown 表 static_assert 护栏——
 * 增删端点必须同步：表 + 本计数 + 方案契约，漏一项=该端点整条 404。
 * v1.1：+/api/rc/net/playpause（迷你播放条 ⏸，移动端/APK 方案）=14
 * v2 三屏重构：+/api/rc/fm/bands、/api/rc/fm/band、/api/rc/netsrcs、/api/rc/cfg=18
 * v2 收音机增强批：+/api/rc/fm/autoscan、/api/rc/fm/step、/api/rc/fm/bw、
 *   /api/rc/fm/den、/api/rc/fm/squelch（收音机界面设置与显示）=23
 * 配置页二期：+/api/rc/netidx、/api/rc/netstn(GET+POST 同路径)、/api/rc/netcat、
 *   /api/rc/fmnames(GET)、/api/rc/fmnamesop、/api/rc/webdav(GET+POST 同路径)、
 *   /api/rc/podrefresh、/api/rc/netreseed = 31（新路径 8 条）
 * WebDAV 页签真形化（docs/远程控制WebDAV页签方案.md §5）：+/api/rc/wd/ls(GET)、
 *   /api/rc/wd/nav、/api/rc/wd/play = 34（新路径 3 条）
 * 配置页 IA 重构（docs/远程控制配置页IA重构方案.md §5 大文本分块协议）：
 *   +/api/rc/txt/begin、/api/rc/txt/chunk、/api/rc/txt/commit、/api/rc/txt/export、
 *   /api/rc/txt/mode（数据源模式切换）、/api/rc/txt/snap（存为本地副本）= 40
 * 配置页五项修复（docs/远程控制配置页五项修复方案.md §3.4）：
 *   +/api/rc/city/search（天气城市名反查，POST JSON 体）= 41
 * 播放进度批（2026-11-18）：+/api/rc/net/seek（拖动定位，POST {"sec"}）= 45 */
#define RC_ENDPOINT_N       47
/* FM 波段 id 上界（RemoteCtl.cpp static_assert 与 RadioBands.h BAND_COUNT-1 对齐；
 * 纯头不 include RadioBands 保持 native 纯净） */
#define RC_BAND_MAX         19
/* 转义暂存缓冲（RemoteCtl.cpp PSRAM 按需分配；sizeof(指针) 误用防线——
 * 数组改指针后 sizeof=指针大小，一律用宏） */
#define RC_ESC1_MAX         224
#define RC_ESC2_MAX         96

/* HTTP 方法（RC_M_OTHER=未识别方法，服务层 405） */
enum
{
    RC_M_GET = 0,
    RC_M_POST = 1,
    RC_M_OPTIONS = 2,
    RC_M_OTHER = 3
};

/* 头解析结果码（0=成功；非 0=直接应答的 HTTP 状态码） */
enum
{
    RC_PARSE_OK = 0,
    RC_PARSE_BAD = 400,        /* 请求行坏/重复 CL/CL 非数字/无路径 */
    RC_PARSE_TE = 411,         /* Transfer-Encoding（含 chunked）一律拒 */
    RC_PARSE_LARGE = 413,      /* Content-Length > RC_BODY_MAX（读体前拒） */
    RC_PARSE_HDRTOOLONG = 431, /* 头块超 RC_HDR_MAX */
};

/* 已解析请求头 */
typedef struct
{
    uint8_t method;      /* RC_M_* */
    int hasXrc;          /* X-RC 头在（值非空）；OPTIONS 豁免由服务层裁决 */
    int expect100;       /* Expect: 100-continue（服务层 417） */
    int te;              /* Transfer-Encoding 出现（解析层直接 411） */
    long contentLen;     /* Content-Length；-1=未携带 */
    char path[RC_PATH_MAX];     /* /api/rc/...（不含查询串，无 ? 时=""） */
    char query[RC_QUERY_MAX];   /* ? 后内容 */
    char origin[RC_ORIGIN_MAX]; /* Origin 头值（trim 后；""=未携带） */
} RcHttpReq;

/* ===== 请求头解析 =====
 * hdr=请求行+各头行（"\r\n\r\n" 之前，不含结束空行）。返回 RC_PARSE_*。
 * 只支持 Content-Length 单一头（重复=400）；hex/空白尾注=400。 */
static int rcHttpParseRequest(const char *hdr, size_t len, RcHttpReq *out);

/* ===== Origin 白名单（方案 §4.1；CSRF 防线之一）=====
 * ""（未携带，curl/工具）=放行；"null"（file:// 等）=拒；主机须 IPv4 字面量且属
 * 127/8 或 RFC1918（10/8、172.16/12、192.168/16）；域名/IPv6 首版一律拒。 */
static int rcOriginAllowed(const char *origin, const char *nasOrigin); /* 1=放行 0=拒；nasOrigin=站点基址精确匹配 */

/* ===== 扁平 JSON 微解析（仅本 API 的扁平整数/短串体；非通用 JSON）===== */
/* 取整数键值 {"k":123}：键精确匹配+值非字符串；负数支持。找到=true。 */
static int rcJsonInt(const char *body, const char *key, long *out);
/* 取字符串键值 {"k":"fm"}：值须带引号；拷入 out（恒 NUL 收尾，截断安全）。 */
static int rcJsonStr(const char *body, const char *key, char *out, size_t cap);
/* 查询串取整数 v=..&off=..（URL 已解码口径，数字键值足够）。 */
static int rcQueryInt(const char *query, const char *key, long *out);

/* ===== 端点参数校验（返回 0=ok；400=缺/坏/越界）===== */
/* 音量：{"v":0..31} 绝对 或 {"adj":-31..31} 相对（基于 cur 钳位）；二者皆无=400 */
static int rcParseVol(const char *body, int cur, int *absOut);
/* 声源：{"to":"fm"|"net"} → *toOut 0=fm 1=net */
static int rcParseSource(const char *body, uint8_t *toOut);
/* FM 定频：{"khz":50..110000}（宽域预检：LW/SW 上限 30000、FM 上限 108000；
 * 精确波段域由设备层 radioBandFreqIn 裁——宽域过≠波段内） */
static int rcParseKhz(const char *body, long *khzOut);
/* 搜台方向：{"dir":"up"|"down"} → *upOut */
static int rcParseDir(const char *body, int *upOut);
/* 通用序号：{"index":0..maxExcl-1} */
static int rcParseIndex(const char *body, int maxExcl, int *idxOut);
/* 网收选台：{"v":-1..200,"idx":0..100000}（v=-1=当前视图类别；精确域设备层裁） */
static int rcParseNetStation(const char *body, int *vOut, int *idxOut);
/* 睡眠：{"min":0..RC_SLEEP_MAX_MIN}（0=取消） */
static int rcParseSleepMin(const char *body, int *minOut);
/* FM 波段切换：{"band":0..RC_BAND_MAX}（三屏重构 v2 批1；域上界与 BAND_COUNT-1 对齐） */
static int rcParseBand(const char *body, int *bandOut);

/* ===== JSON 字符串转义（rcJsonEscape）=====
 * ", \, <0x20 → \u00XX（\n\r\t 走短转义）；UTF-8 多字节原样透传。
 * 恒 NUL 收尾（cap 含 NUL 位）；返回写入长度（截断安全）。 */
static size_t rcJsonEscape(const char *in, char *out, size_t cap);

/* ===== NAS 站点基址推导（设备入口页用；方案 §3.4）=====
 * base_url（OTA 服务器地址，如 "http://ieomkg.myds.me:20001/my4732radio"）截取
 * scheme://host:port 段（到路径前）。成功=1 并写 out；空/无 scheme=0。 */
static int rcNasBase(const char *baseUrl, char *out, size_t cap);

/* ===== 实现 ===== */

/* 大小写不敏感前缀匹配（头名比对内部用） */
static inline int rc_ieq_prefix(const char *line, const char *prefix)
{
    while (*prefix)
    {
        char a = *line, b = *prefix;
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return 0;
        line++;
        prefix++;
    }
    return 1;
}

/* 取头值：跳过 "name:" 后空白，trim 尾 \r，拷入 out（NUL 收尾，截断安全） */
static void rc_hdr_value(const char *p, char *out, size_t cap)
{
    while (*p == ' ' || *p == '\t') p++;
    size_t n = 0;
    while (*p && *p != '\r' && *p != '\n')
    {
        if (n + 1 < cap) out[n++] = *p;
        p++;
    }
    out[n] = '\0';
}

static int rcHttpParseRequest(const char *hdr, size_t len, RcHttpReq *out)
{
    memset(out, 0, sizeof(*out));
    out->contentLen = -1;
    if (!hdr || len == 0) return RC_PARSE_BAD;

    /* 请求行：METHOD SP PATH SP HTTP/x.x */
    const char *p = hdr;
    const char *end = hdr + len;
    if (rc_ieq_prefix(p, "get ") && p[3] == ' ')
        out->method = RC_M_GET;
    else if (rc_ieq_prefix(p, "post ") && p[4] == ' ')
        out->method = RC_M_POST;
    else if (rc_ieq_prefix(p, "options ") && p[7] == ' ')
        out->method = RC_M_OPTIONS;
    else
        out->method = RC_M_OTHER;
    while (p < end && *p != ' ') p++; /* 跳过方法 */
    while (p < end && *p == ' ') p++; /* 跳空白 */
    /* 路径：到下一空白；? 切查询串 */
    size_t n = 0;
    while (p < end && *p != ' ' && *p != '\r' && *p != '\n')
    {
        char c = *p;
        if (c == '?')
        {
            size_t q = 0;
            p++;
            while (p < end && *p != ' ' && *p != '\r' && *p != '\n')
            {
                if (q + 1 < sizeof(out->query)) out->query[q++] = *p;
                p++;
            }
            out->query[q] = '\0';
            break;
        }
        if (n + 1 < sizeof(out->path)) out->path[n++] = c;
        p++;
    }
    out->path[n] = '\0';
    if (!out->path[0]) return RC_PARSE_BAD;

    /* 各头行 */
    while (p < end && *p != '\n') p++; /* 越过请求行 */
    while (p < end)
    {
        while (p < end && (*p == '\r' || *p == '\n')) p++;
        if (p >= end) break;
        if (rc_ieq_prefix(p, "x-rc:"))
            out->hasXrc = 1; /* 值非空即可（页面恒发 "1"；校验位只记在/不在） */
        else if (rc_ieq_prefix(p, "content-length:"))
        {
            if (out->contentLen >= 0) return RC_PARSE_BAD; /* 重复 Content-Length */
            const char *v = p + 15;
            while (*v == ' ' || *v == '\t') v++;
            if (*v < '0' || *v > '9') return RC_PARSE_BAD;
            long cl = 0;
            while (*v >= '0' && *v <= '9')
            {
                cl = cl * 10 + (*v - '0');
                if (cl > RC_BODY_MAX) cl = RC_BODY_MAX + 1; /* 防长数字溢出，够判 413 */
                v++;
            }
            if (*v && *v != ' ' && *v != '\t' && *v != '\r') return RC_PARSE_BAD;
            out->contentLen = cl;
        }
        else if (rc_ieq_prefix(p, "transfer-encoding:"))
            out->te = 1;
        else if (rc_ieq_prefix(p, "expect:"))
        {
            char val[24];
            rc_hdr_value(p + 7, val, sizeof(val));
            if (strstr(val, "100-continue")) out->expect100 = 1;
        }
        else if (rc_ieq_prefix(p, "origin:"))
            rc_hdr_value(p + 7, out->origin, sizeof(out->origin));
        while (p < end && *p != '\n') p++;
    }

    if (out->te) return RC_PARSE_TE;
    if (out->contentLen > RC_BODY_MAX) return RC_PARSE_LARGE;
    return RC_PARSE_OK;
}

/* nasOrigin：设备主配置的站点基址（rcNasBase(otaUrl)，scheme://host[:port]）——
 * 2026-11-15 RC 页面正式上 NAS 公网（docs/远程控制方案.md §3.3）后，跨源页面
 * Origin=域名（http://ieomkg.myds.me:20001），旧白名单只认 IPv4 私网字面量=扫描/
 * 选台 fetch 全 403（用户公网页面实锤）。精确匹配 strcmp：跟随 otaUrl 配置动变，
 * 攻击者需先篡改设备 OTA 配置（写保护已有）才有意义。传 NULL=不启用（无配置）。 */
static int rcOriginAllowed(const char *origin, const char *nasOrigin)
{
    if (!origin || !origin[0]) return 1; /* 无 Origin（curl/工具）放行 */
    if (strcmp(origin, "null") == 0) return 0;
    if (nasOrigin && nasOrigin[0] && strcmp(origin, nasOrigin) == 0) return 1;
    /* scheme://host[:port][/path] → 取 host 段 */
    const char *h = strstr(origin, "://");
    h = h ? h + 3 : origin;
    char host[40];
    size_t n = 0;
    while (h[n] && h[n] != ':' && h[n] != '/' && n + 1 < sizeof(host))
    {
        host[n] = h[n]; /* 逐字拷贝（初版只计数未拷贝=host 未初始化垃圾，native 测试实锤） */
        n++;
    }
    host[n] = '\0';
    /* 仅 IPv4 点分字面量 */
    int part[4], pi = 0;
    const char *s = host;
    while (*s && pi < 4)
    {
        if (*s < '0' || *s > '9') return 0;
        long v = 0, d = 0;
        while (*s >= '0' && *s <= '9')
        {
            v = v * 10 + (*s - '0');
            if (++d > 3) return 0;
            s++;
        }
        part[pi++] = (int)v;
        if (*s == '.')
        {
            s++;
            continue;
        }
        break;
    }
    if (*s || pi != 4) return 0;
    for (int i = 0; i < 4; i++)
        if (part[i] > 255) return 0;
    if (part[0] == 127) return 1;                      /* 127/8 */
    if (part[0] == 10) return 1;                       /* 10/8 */
    if (part[0] == 192 && part[1] == 168) return 1;    /* 192.168/16 */
    if (part[0] == 172 && part[1] >= 16 && part[1] <= 31) return 1; /* 172.16/12 */
    return 0;
}

/* 找 "key" 精确 token（前后是引号），返回值起点（':' 后第一个非空白）或 NULL。
 * 逐字符推进（禁 p+=klen 快进：短体上可越过 NUL 读进复用缓冲的陈旧请求残迹，
 * 真机实锤「city-only 体误报 podUrl 须为字符串」——stale 匹配假阳性）。 */
static const char *rc_json_seek(const char *body, const char *key)
{
    if (!body) return NULL;
    size_t klen = strlen(key);
    const char *p = body;
    while ((p = strchr(p, '"')) != NULL)
    {
        p++;
        if (strncmp(p, key, klen) == 0 && p[klen] == '"')
        {
            const char *v = p + klen + 1;
            while (*v == ' ' || *v == '\t') v++;
            if (*v == ':')
            {
                v++;
                while (*v == ' ' || *v == '\t') v++;
                return v;
            }
        }
        p++; /* 单步推进：绝不越过本请求的 NUL 结尾 */
    }
    return NULL;
}

static int rcJsonInt(const char *body, const char *key, long *out)
{
    const char *v = rc_json_seek(body, key);
    if (!v || *v == '"' || (*v != '-' && (*v < '0' || *v > '9'))) return 0;
    int neg = 0;
    if (*v == '-')
    {
        neg = 1;
        v++;
        if (*v < '0' || *v > '9') return 0;
    }
    long acc = 0;
    while (*v >= '0' && *v <= '9')
    {
        acc = acc * 10 + (*v - '0');
        if (acc > 100000000L) acc = 100000000L; /* 防溢出（本 API 值域远小于此） */
        v++;
    }
    *out = neg ? -acc : acc;
    return 1;
}

static int rcJsonStr(const char *body, const char *key, char *out, size_t cap)
{
    const char *v = rc_json_seek(body, key);
    if (!v || *v != '"') return 0;
    v++;
    size_t n = 0;
    while (*v && *v != '"')
    {
        if (*v == '\\' && v[1]) v++; /* 粗略吞转义（本 API 枚举串不含转义） */
        if (n + 1 < cap) out[n++] = *v;
        v++;
    }
    out[n] = '\0';
    return *v == '"' ? 1 : 0; /* 闭引号缺失=坏体 */
}

/* 严格 JSON 字符串（频率别名等自由文本）：不解释转义（页面用 UTF-8 原字面量），
 * 拒绝反斜杠/裸引号/C0/DEL；超 cap 返回 -2，缺字段/坏体返回 0。 */
static int rcJsonStrStrict(const char *body, const char *key, char *out, size_t cap)
{
    const char *v = rc_json_seek(body, key);
    if (!v || *v != '"') return 0;
    v++;
    size_t n = 0;
    while (*v)
    {
        unsigned char c = (unsigned char)*v;
        if (c == '\\') return -1; /* 不接受 \n/\uXXXX/\" 等转义 */
        if (c == '"')
        {
            v++;
            while (*v == ' ' || *v == '\t' || *v == '\r' || *v == '\n') v++;
            if (*v != ',' && *v != '}') return -1; /* 裸引号后还有内容=坏体 */
            out[n] = '\0';
            return 1;
        }
        if (c < 0x20 || c == 0x7F) return -1;
        if (n + 1 >= cap) return -2;
        out[n++] = (char)c;
        v++;
    }
    return 0; /* 闭引号缺失 */
}

static int rcQueryInt(const char *query, const char *key, long *out)
{
    if (!query) return 0;
    size_t klen = strlen(key);
    const char *p = query;
    while (*p)
    {
        if (strncmp(p, key, klen) == 0 && p[klen] == '=')
        {
            const char *v = p + klen + 1;
            int neg = 0;
            if (*v == '-')
            {
                neg = 1;
                v++;
            }
            if (*v < '0' || *v > '9') return 0;
            long acc = 0;
            while (*v >= '0' && *v <= '9')
            {
                acc = acc * 10 + (*v - '0');
                if (acc > 100000000L) acc = 100000000L;
                v++;
            }
            *out = neg ? -acc : acc;
            return 1;
        }
        while (*p && *p != '&') p++;
        if (*p == '&') p++;
    }
    return 0;
}

/* ===== 天气城市搜索查询分类（docs/远程控制配置页五项修复方案.md §3.4）=====
 * 与门户 hWeatherSearch（WifiProv.cpp:925-972）同口径：
 *   RC_CITY_Q_NONE=空/纯 ASCII（上层回空表，不报错）
 *   RC_CITY_Q_CODE=纯数字 6..12 位（按码精确反查）
 *   RC_CITY_Q_NAME=含非 ASCII（按名多段搜索）
 *   RC_CITY_Q_LONG=字节长 >24（上层 400 bad_param）
 * 纯逻辑（native 可测；RcCmdLogic.h 禁平台依赖）。 */
#define RC_CITY_Q_NONE 0
#define RC_CITY_Q_CODE 1
#define RC_CITY_Q_NAME 2
#define RC_CITY_Q_LONG 3
#define RC_CITY_Q_MAX_BYTES 24

static int rcCityQueryKind(const char *q)
{
    if (!q || !q[0]) return RC_CITY_Q_NONE;
    size_t n = strlen(q);
    if (n > RC_CITY_Q_MAX_BYTES) return RC_CITY_Q_LONG;
    int digits = (n >= 6 && n <= 12) ? 1 : 0;
    if (digits)
        for (size_t i = 0; i < n; i++)
            if (q[i] < '0' || q[i] > '9') { digits = 0; break; }
    if (digits) return RC_CITY_Q_CODE;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)q[i] >= 0x80) return RC_CITY_Q_NAME;
    return RC_CITY_Q_NONE;
}

static int rcParseVol(const char *body, int cur, int *absOut)
{
    long v;
    if (rcJsonInt(body, "v", &v))
    {
        if (v < 0 || v > 31) return 400;
        *absOut = (int)v;
        return 0;
    }
    if (rcJsonInt(body, "adj", &v))
    {
        if (v < -31 || v > 31) return 400;
        int r = cur + (int)v;
        if (r < 0) r = 0;
        if (r > 31) r = 31;
        *absOut = r;
        return 0;
    }
    return 400;
}

static int rcParseSource(const char *body, uint8_t *toOut)
{
    char to[12];
    if (!rcJsonStr(body, "to", to, sizeof(to))) return 400;
    if (strcmp(to, "fm") == 0)
    {
        *toOut = 0;
        return 0;
    }
    if (strcmp(to, "net") == 0)
    {
        *toOut = 1;
        return 0;
    }
    return 400;
}

static int rcParseKhz(const char *body, long *khzOut)
{
    long k;
    if (!rcJsonInt(body, "khz", &k)) return 400;
    if (k < 50 || k > 110000) return 400; /* 宽域（LW/SW≤30000，FM≤108000）；波段域设备层裁 */
    *khzOut = k;
    return 0;
}

static int rcParseDir(const char *body, int *upOut)
{
    char d[8];
    if (!rcJsonStr(body, "dir", d, sizeof(d))) return 400;
    if (strcmp(d, "up") == 0)
    {
        *upOut = 1;
        return 0;
    }
    if (strcmp(d, "down") == 0)
    {
        *upOut = 0;
        return 0;
    }
    return 400;
}

static int rcParseIndex(const char *body, int maxExcl, int *idxOut)
{
    long i;
    if (!rcJsonInt(body, "index", &i)) return 400;
    if (i < 0 || i >= maxExcl) return 400;
    *idxOut = (int)i;
    return 0;
}

static int rcParseNetStation(const char *body, int *vOut, int *idxOut)
{
    long v, i;
    if (!rcJsonInt(body, "v", &v)) return 400;
    if (!rcJsonInt(body, "idx", &i)) return 400;
    if (v < -1 || v > 200) return 400;
    if (i < 0 || i > 100000) return 400;
    *vOut = (int)v;
    *idxOut = (int)i;
    return 0;
}

static int rcParseSleepMin(const char *body, int *minOut)
{
    long m;
    if (!rcJsonInt(body, "min", &m)) return 400;
    if (m < 0 || m > RC_SLEEP_MAX_MIN) return 400;
    *minOut = (int)m;
    return 0;
}

static int rcParseBand(const char *body, int *bandOut)
{
    long b;
    if (!rcJsonInt(body, "band", &b)) return 400;
    if (b < 0 || b > RC_BAND_MAX) return 400;
    *bandOut = (int)b;
    return 0;
}

static size_t rcJsonEscape(const char *in, char *out, size_t cap)
{
    size_t n = 0;
    if (cap == 0) return 0;
    for (; in && *in; in++)
    {
        unsigned char c = (unsigned char)*in;
        char tmp[8];
        const char *rep = NULL;
        if (c == '"') rep = "\\\"";
        else if (c == '\\') rep = "\\\\";
        else if (c == '\n') rep = "\\n";
        else if (c == '\r') rep = "\\r";
        else if (c == '\t') rep = "\\t";
        else if (c < 0x20)
        {
            snprintf(tmp, sizeof(tmp), "\\u%04X", (unsigned)c);
            rep = tmp;
        }
        if (rep)
        {
            size_t rl = strlen(rep);
            if (n + rl + 1 > cap) break;
            memcpy(out + n, rep, rl);
            n += rl;
        }
        else
        {
            if (n + 2 > cap) break;
            out[n++] = (char)c;
        }
    }
    out[n] = '\0';
    return n;
}

static int rcNasBase(const char *baseUrl, char *out, size_t cap)
{
    if (!baseUrl || !baseUrl[0]) return 0;
    /* 须 http:// 或 https:// 开头（与 OtaUrl 校验哲学一致） */
    const char *h = NULL;
    if (strncmp(baseUrl, "http://", 7) == 0) h = baseUrl + 7;
    else if (strncmp(baseUrl, "https://", 8) == 0) h = baseUrl + 8;
    else return 0;
    /* 截到路径前（scheme://host[:port] 整段） */
    const char *e = h;
    while (*e && *e != '/' && *e != '?' && *e != '#') e++;
    size_t n = (size_t)(e - baseUrl);
    if (n == 0 || n + 1 > cap) return 0;
    memcpy(out, baseUrl, n);
    out[n] = '\0';
    return 1;
}

/* ===== 配置页二期（docs/远程控制配置页二期方案.md §4；目录/FM 名编辑）===== */

#define RC_CFG_NAME_MAX 48 /* CFG_NAME_MAX 镜像（本头纯逻辑不引 ConfigStore；使用方 static_assert） */
#define RC_CFG_URL_MAX 160 /* CFG_URL_MAX 镜像 */
/* 两个分页常量语义不同、勿混：
 *   RC_FM_PAGE_N      = fmnames 台名表每页条数（GET /api/rc/fmnames）
 *   RC_PRESETS_PAGE_N = 节目清单每波段预置台每页条数（GET /api/rc/fm/presets?band=）
 * 均按播放态 lwip pbuf 饿死窗口 ~2.3KB 定档（24 条 ≈2KB 实测稳，见上方
 * RC_NET_PAGE_N 注释）；2026-11-15 配置页五项修复互审 P0-1。 */
#define RC_FM_PAGE_N 12      /* fmnames 每页条数：播放态 pbuf 饿死窗口实测 ~1.2KB 稳（67 条=6 页；
                              * 24 条 ~2.4KB 在播放态 8s 超时——2026-11-15 用户「加载慢」实锤） */
#define RC_PRESETS_PAGE_N 12 /* 节目清单每页预置台条数（同上：17 台大波段 24 条 ~2KB 播放态挂死） */

/* ===== FM 台名纯文本批量编辑（2026-11-15 用户定案：不要逐行表格，直接写文本） =====
 * 每行 `频率[,单位],台名`：
 *   91.1 MHz,北京人民广播电台文艺广播
 *   87.8MHz, 天津娱乐调频
 *   5000,授时台                （省略单位=kHz）
 * 单位 MHz/mhz/kHz/khz 大小写不敏感；逗号支持半角/全角；空行与 # 注释跳过；
 * 同频后者覆盖；结果按频率升序（ConfigStore 二分查依赖升序）。
 * 返回 0=成功；非 0=失败（*errLine 行号 1 基，err 人类可读原因）。 */
typedef struct
{
    uint32_t khz;
    uint16_t line; /* 来源行号（波段校验错误定位） */
    char name[RC_CFG_NAME_MAX + 1];
} RcFmNameEntry;

/* UTF-8 安全截断（最多 cap-1 字节，不劈多字节字符） */
static void rcClipUtf8(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return;
    size_t n = 0;
    while (src && src[n] && n + 1 < cap)
    {
        unsigned char c = (unsigned char)src[n];
        size_t l = (c < 0x80) ? 1 : ((c & 0xE0) == 0xC0) ? 2 : ((c & 0xF0) == 0xE0) ? 3 : ((c & 0xF8) == 0xF0) ? 4 : 1;
        if (n + l > cap - 1) break;
        memcpy(dst + n, src + n, l);
        n += l;
    }
    dst[n] = 0;
}

static int rcFmParseErr(int *lineOut, char *err, size_t cap, int lineNo, const char *msg)
{
    if (lineOut) *lineOut = lineNo;
    if (err && cap) snprintf(err, cap, "%s", msg);
    return 1;
}

/* 频率子串：整数/小数 + 可选单位；无单位=kHz。成功返回 1。 */
static int rcFmParseFreq(const char *s, uint32_t *khzOut, const char **msg)
{
    while (*s == ' ' || *s == '\t') s++;
    if (*s < '0' || *s > '9') { *msg = "频率无效"; return 0; }
    uint32_t ip = 0;
    while (*s >= '0' && *s <= '9')
    {
        ip = ip * 10u + (uint32_t)(*s - '0');
        if (ip > 1000000u) { *msg = "频率过大"; return 0; }
        s++;
    }
    int frac = 0, fd = 0;
    if (*s == '.')
    {
        s++;
        if (*s < '0' || *s > '9') { *msg = "频率无效"; return 0; }
        while (*s >= '0' && *s <= '9')
        {
            if (fd < 3) { frac = frac * 10 + (*s - '0'); fd++; }
            s++;
        }
    }
    while (*s == ' ' || *s == '\t') s++;
    int isMhz = 0;
    if (s[0] && s[1] && s[2] &&
        (s[0] == 'm' || s[0] == 'M') && (s[1] == 'h' || s[1] == 'H') && (s[2] == 'z' || s[2] == 'Z'))
    {
        isMhz = 1;
        s += 3;
    }
    else if (s[0] && s[1] && s[2] &&
             (s[0] == 'k' || s[0] == 'K') && (s[1] == 'h' || s[1] == 'H') && (s[2] == 'z' || s[2] == 'Z'))
        s += 3;
    while (*s == ' ' || *s == '\t') s++;
    if (*s) { *msg = "频率格式无效"; return 0; }
    uint32_t mul = (fd == 0) ? 1000u : (fd == 1) ? 100u : (fd == 2) ? 10u : 1u;
    uint32_t khz;
    if (isMhz)
        khz = ip * 1000u + (uint32_t)frac * mul;
    else
        khz = ip + (((uint32_t)frac * mul) >= 500u ? 1u : 0u);
    if (khz == 0 || khz > 200000u) { *msg = "频率超出范围"; return 0; }
    *khzOut = khz;
    return 1;
}

static int rcFmNamesParse(const char *text, RcFmNameEntry *out, int cap, int *n,
                          int *errLine, char *err, size_t errCap)
{
    if (!out || !n) return 1;
    *n = 0;
    int lineNo = 0;
    const char *p = text ? text : "";
    while (*p)
    {
        const char *e = strchr(p, '\n');
        size_t L = e ? (size_t)(e - p) : strlen(p);
        lineNo++;
        const char *s = p, *t = p + L;
        while (s < t && (*s == ' ' || *s == '\t' || *s == '\r')) s++;
        while (t > s && (t[-1] == ' ' || t[-1] == '\t' || t[-1] == '\r')) t--;
        if (s < t && *s != '#')
        {
            /* 半角逗号或全角逗号（EF BC 8C） */
            const char *comma = NULL;
            size_t commaLen = 0;
            for (const char *q = s; q < t; q++)
            {
                if (*q == ',') { comma = q; commaLen = 1; break; }
                if ((unsigned char)q[0] == 0xEF && q + 2 < t &&
                    (unsigned char)q[1] == 0xBC && (unsigned char)q[2] == 0x8C)
                {
                    comma = q;
                    commaLen = 3;
                    break;
                }
            }
            if (!comma) return rcFmParseErr(errLine, err, errCap, lineNo, "缺少逗号");
            char fb[40];
            size_t fl = (size_t)(comma - s);
            if (fl >= sizeof(fb)) return rcFmParseErr(errLine, err, errCap, lineNo, "频率过长");
            memcpy(fb, s, fl);
            fb[fl] = 0;
            uint32_t khz = 0;
            const char *msg = NULL;
            if (!rcFmParseFreq(fb, &khz, &msg))
                return rcFmParseErr(errLine, err, errCap, lineNo, msg ? msg : "频率无效");
            const char *ns = comma + commaLen, *nt = t;
            while (ns < nt && (*ns == ' ' || *ns == '\t')) ns++;
            while (nt > ns && (nt[-1] == ' ' || nt[-1] == '\t')) nt--;
            if (ns >= nt) return rcFmParseErr(errLine, err, errCap, lineNo, "名称为空");
            char big[192 + 1];
            size_t cp = (size_t)(nt - ns);
            if (cp > sizeof(big) - 1) cp = sizeof(big) - 1;
            memcpy(big, ns, cp);
            big[cp] = 0;
            char nm[RC_CFG_NAME_MAX + 1];
            rcClipUtf8(nm, sizeof(nm), big);
            if (!nm[0]) return rcFmParseErr(errLine, err, errCap, lineNo, "名称为空");
            /* 升序插入；同频后者覆盖 */
            int pos = *n;
            for (int i = 0; i < *n; i++)
            {
                if (out[i].khz == khz || out[i].khz > khz) { pos = i; break; }
            }
            if (pos < *n && out[pos].khz == khz)
            {
                snprintf(out[pos].name, sizeof(out[pos].name), "%s", nm);
                out[pos].line = (uint16_t)lineNo;
            }
            else
            {
                if (*n >= cap) return rcFmParseErr(errLine, err, errCap, lineNo, "条目超过上限");
                memmove(out + pos + 1, out + pos, sizeof(RcFmNameEntry) * (size_t)(*n - pos));
                out[pos].khz = khz;
                out[pos].line = (uint16_t)lineNo;
                snprintf(out[pos].name, sizeof(out[pos].name), "%s", nm);
                (*n)++;
            }
        }
        if (!e) break;
        p = e + 1;
    }
    return 0;
}

/* 文本安全预检：拒 '"' 与 '\'（互审 P2-12/13——护 RC_ESC1_MAX=224 转义预算 +
 * rcJsonStr 反斜杠粗解码损坏面；业务校验仍由 ConfigStore 单一真源）。0=合法 422 */
static int rcTxtSafe(const char *s)
{
    for (; s && *s; s++)
        if (*s == '"' || *s == '\\') return 422;
    return 0;
}

/* 字符串字段出现判定（缺键 vs 空串二义——WebDAV 缺字段=不动该键语义必需） */
static int rcJsonHasStr(const char *body, const char *key)
{
    const char *v = rc_json_seek(body, key);
    return v && *v == '"';
}

/* CAS 版本：epoch/gen 缺键按 0（门户 verMatch 同账，互审 P1-8） */
static void rcJsonVerOf(const char *body, long *epochOut, long *genOut)
{
    long e = 0, g = 0;
    rcJsonInt(body, "epoch", &e);
    rcJsonInt(body, "gen", &g);
    *epochOut = e;
    *genOut = g;
}

/* 分类操作 {act:add|rename|del, id?, name?, confirm?, epoch, gen} */
typedef struct RcNetCatOp
{
    int act;  /* 0=add 1=rename 2=del */
    long id;
    char name[RC_CFG_NAME_MAX + 1];
    int confirm;
    long epoch, gen;
} RcNetCatOp;

static int rcParseNetCatOp(const char *body, RcNetCatOp *o)
{
    memset(o, 0, sizeof(*o));
    char act[8];
    long cf = 0;
    if (!rcJsonStr(body, "act", act, sizeof(act))) return 400;
    if (strcmp(act, "add") == 0) o->act = 0;
    else if (strcmp(act, "rename") == 0) o->act = 1;
    else if (strcmp(act, "del") == 0) o->act = 2;
    else return 400;
    rcJsonInt(body, "id", &o->id);
    rcJsonInt(body, "confirm", &cf);
    o->confirm = cf != 0;
    rcJsonStr(body, "name", o->name, sizeof(o->name));
    if (rcTxtSafe(o->name)) return 422;
    if ((o->act == 0 || o->act == 1) && !o->name[0]) return 422;
    if ((o->act == 1 || o->act == 2) && o->id <= 0) return 400;
    rcJsonVerOf(body, &o->epoch, &o->gen);
    return 0;
}

/* 台操作 {act:set|del|move, cat, idx, name?, url?, status?, dir?, epoch, gen} */
typedef struct RcNetStnOp
{
    int act; /* 0=set 1=del 2=move */
    long cat, idx, status, dir;
    char name[RC_CFG_NAME_MAX + 1];
    char url[RC_CFG_URL_MAX + 1];
    long epoch, gen;
} RcNetStnOp;

static int rcParseNetStnOp(const char *body, RcNetStnOp *o)
{
    memset(o, 0, sizeof(*o));
    o->status = 3; /* 缺省=untested（门户 doc["status"]|3 同账） */
    char act[8];
    if (!rcJsonStr(body, "act", act, sizeof(act))) return 400;
    if (strcmp(act, "set") == 0) o->act = 0;
    else if (strcmp(act, "del") == 0) o->act = 1;
    else if (strcmp(act, "move") == 0) o->act = 2;
    else return 400;
    if (!rcJsonInt(body, "cat", &o->cat) || o->cat <= 0) return 400; /* catId 从 1 起（门户同款） */
    if (!rcJsonInt(body, "idx", &o->idx) || o->idx < -1) return 400; /* set: -1=追加 */
    if (o->act == 0)
    {
        rcJsonStr(body, "name", o->name, sizeof(o->name));
        rcJsonStr(body, "url", o->url, sizeof(o->url));
        rcJsonInt(body, "status", &o->status);
        if (o->status < 0 || o->status > 3) return 400;
        if (rcTxtSafe(o->name) || rcTxtSafe(o->url)) return 422;
        if (!o->name[0] || !o->url[0]) return 422;
    }
    else if (o->act == 1)
    {
        if (o->idx < 0) return 400;
    }
    else if (o->act == 2)
    {
        if (o->idx < 0) return 400;
        if (!rcJsonInt(body, "dir", &o->dir)) return 400;
        if (o->dir != -1 && o->dir != 1) return 400; /* j=idx+dir（ConfigStore mutMoveStn） */
    }
    rcJsonVerOf(body, &o->epoch, &o->gen);
    return 0;
}

/* FM 台名单条操作 {act:add|set|del, idx?, khz?, name?}（设备端读改写整表） */
typedef struct RcFmNameOp
{
    int act; /* 0=add 1=set 2=del */
    long idx, khz;
    char name[RC_CFG_NAME_MAX + 1];
} RcFmNameOp;

/* ===== WebDAV 页签（docs/远程控制WebDAV页签方案.md §5.2/§5.3）===== */

/* WD 浏览导航 {idx:N} 或 {act:up|root|reload}（二选一；都给=idx 优先） */
typedef struct RcWdNavOp
{
    int hasIdx;
    long idx; /* ≥0=进入第 idx 项 */
    int act;  /* 0=idx 形态 1=up 2=root 3=reload */
} RcWdNavOp;

static int rcParseWdNav(const char *body, RcWdNavOp *o)
{
    memset(o, 0, sizeof(*o));
    long idx = 0;
    char act[8];
    if (rcJsonInt(body, "idx", &idx))
    {
        if (idx < 0 || idx > 100000) return 400; /* 上界=WebDav 条目容量的宽域预检 */
        o->hasIdx = 1;
        o->idx = idx;
        return 0;
    }
    if (!rcJsonStr(body, "act", act, sizeof(act))) return 400;
    if (strcmp(act, "up") == 0) o->act = 1;
    else if (strcmp(act, "root") == 0) o->act = 2;
    else if (strcmp(act, "reload") == 0) o->act = 3;
    else return 400;
    return 0;
}

/* WD 点播 {idx:N, gen:G}（gen=页面最近已知浏览代数，执行期严格校验防陈旧） */
typedef struct RcWdPlayOp
{
    long idx, gen;
    int hasGen;
} RcWdPlayOp;

static int rcParseWdPlay(const char *body, RcWdPlayOp *o)
{
    memset(o, 0, sizeof(*o));
    if (!rcJsonInt(body, "idx", &o->idx)) return 400;
    if (o->idx < 0 || o->idx > 100000) return 400;
    long g = 0;
    if (rcJsonInt(body, "gen", &g))
    {
        if (g < 0) return 400;
        o->gen = g;
        o->hasGen = 1;
    } /* gen 缺省=0（早期页面兼容；设备 gen 从 0 起，首载前本就无可播条目） */
    return 0;
}

static int rcParseFmNameOp(const char *body, RcFmNameOp *o)
{
    memset(o, 0, sizeof(*o));
    char act[8];
    if (!rcJsonStr(body, "act", act, sizeof(act))) return 400;
    if (strcmp(act, "add") == 0) o->act = 0;
    else if (strcmp(act, "set") == 0) o->act = 1;
    else if (strcmp(act, "del") == 0) o->act = 2;
    else return 400;
    rcJsonInt(body, "idx", &o->idx);
    rcJsonInt(body, "khz", &o->khz);
    rcJsonStr(body, "name", o->name, sizeof(o->name));
    if (rcTxtSafe(o->name)) return 422;
    if (o->act == 0)
    {
        if (o->khz <= 0 || !o->name[0]) return 422;
    }
    else if (o->act == 1)
    {
        if (o->idx < 0) return 400;
        if (o->khz <= 0 && !o->name[0]) return 422; /* 至少改一样 */
    }
    else if (o->idx < 0) return 400;
    return 0;
}

/* ===== 节目清单纯文本批量编辑（2026-11-15 用户定案，与 §12 频率名称同一思路）=====
 * 每行：
 *   #频段名称          ← 分组标签（仅注释性，不影响归类）
 *   频率[,台名]        ← 逗号可省略=无名预置；频率解析同 rcFmParseFreq
 * 同频后者覆盖；条目保持文本顺序（预置表=槽位表，槽位序即轮盘序——
 * **禁整抄 rcFmNamesParse 的升序插入**）；名称与 cfgValidUtf8 同账（C0/DEL 拒）。
 * 归段（khz→波段）不在本函数：归段表由调用方传入（见 rcPresetsAssignBand）。 */
typedef struct
{
    uint32_t khz;
    uint16_t line; /* 来源行号（归段/波段校验错误定位） */
    char name[RC_CFG_NAME_MAX + 1];
} RcPstEntry;

/* 与 ConfigValidate.h cfgValidUtf8 同账：拒 C0/DEL 控制字符与非法 UTF-8 续字节 */
static int rcUtf8NameOk(const char *s)
{
    size_t n = 0;
    while (s[n])
    {
        unsigned char c = (unsigned char)s[n];
        if (c < 0x20 || c == 0x7F) return 0;
        if (c < 0x80) { n++; continue; }
        int cont = (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : -1;
        if (cont < 0) return 0;
        for (int i = 1; i <= cont; i++)
        {
            unsigned char cc = (unsigned char)s[n + i];
            if (cc == 0 || (cc & 0xC0) != 0x80) return 0;
        }
        n += (size_t)(cont + 1);
    }
    return 1;
}

/* 严格 UTF-8（别名 API 用）：拒过长编码、代理区、>U+10FFFF、C0/C1/DEL；
 * 与 ConfigValidate.h cfgValidUtf8Strict 同账。maxBytes 按字节计。 */
static int rcUtf8NameStrict(const char *s, size_t maxBytes)
{
    if (!s) return 0;
    size_t n = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p)
    {
        unsigned char c = *p;
        if (c < 0x80)
        {
            if (c < 0x20 || c == 0x7F) return 0;
            p++; n++;
        }
        else if (c >= 0xC2 && c <= 0xDF)
        {
            if (!p[1] || (p[1] & 0xC0) != 0x80) return 0;
            unsigned cp = ((unsigned)(c & 0x1F) << 6) | (unsigned)(p[1] & 0x3F);
            if (cp < 0x80 || (cp >= 0x80 && cp <= 0x9F)) return 0;
            p += 2; n += 2;
        }
        else if (c >= 0xE0 && c <= 0xEF)
        {
            if (!p[1] || !p[2] || (p[1] & 0xC0) != 0x80 || (p[2] & 0xC0) != 0x80) return 0;
            if (c == 0xE0 && p[1] < 0xA0) return 0;
            if (c == 0xED && p[1] >= 0xA0) return 0;
            p += 3; n += 3;
        }
        else if (c >= 0xF0 && c <= 0xF4)
        {
            if (!p[1] || !p[2] || !p[3] || (p[1] & 0xC0) != 0x80 ||
                (p[2] & 0xC0) != 0x80 || (p[3] & 0xC0) != 0x80) return 0;
            if (c == 0xF0 && p[1] < 0x90) return 0;
            if (c == 0xF4 && p[1] > 0x8F) return 0;
            p += 4; n += 4;
        }
        else return 0;
        if (n > maxBytes) return 0;
    }
    return n <= maxBytes;
}

/* ===== 频率别名单条操作 {band,khz,name}（name=""=删除）=====
 * 严格 JSON 字符串：不接受转义/裸引号/控制字符；名称 49B 必须 422（不能截断）。 */
#define RC_FREQ_ALIAS_BUF 256
typedef struct RcFreqAliasReq
{
    long band, khz;
    char name[RC_FREQ_ALIAS_BUF];
} RcFreqAliasReq;

static int rcParseFreqAlias(const char *body, RcFreqAliasReq *o)
{
    memset(o, 0, sizeof(*o));
    if (!rcJsonInt(body, "band", &o->band) || !rcJsonInt(body, "khz", &o->khz))
        return 400;
    if (o->band < 0 || o->band > RC_BAND_MAX || o->khz <= 0 || o->khz > 200000)
        return 422;
    int sr = rcJsonStrStrict(body, "name", o->name, sizeof(o->name));
    if (sr == -2)
        return 422;
    if (sr != 1)
        return 400;
    /* 首尾空白裁剪（页面也 trim；设备端再收口一次，防直连 API 存进不可见空格）。 */
    size_t rawLen = strlen(o->name);
    char *p = o->name;
    while (*p == ' ' || *p == '\t')
        p++;
    size_t len = strlen(p);
    while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\t'))
        p[--len] = '\0';
    if (p != o->name)
        memmove(o->name, p, len + 1);
    if (rawLen > 0 && len == 0)
        return 422; /* 全空白≠删除（删除必须显式空串） */
    if (len > RC_CFG_NAME_MAX)
        return 422;
    if (len > 0)
    {
        if (!rcUtf8NameStrict(o->name, RC_CFG_NAME_MAX))
            return 422;
    }
    return 0;
}

/* 归段：闭区间 lo≤khz≤hi，band 序（升序 id）首中；未命中返回 -1。
 * lo/hi 数组由调用方从运行态 RADIO_BANDS 组装（前 CFG_BAND_MAX 项）。
 * 已验证：band 序首中与 lo 升序首中在本波段表等价（交叠段胜者一致）；§28
 * 装载钳制 radioBandFreqIn 同为 lo/hi 直比——归段命中即必过钳制。 */
static int rcPresetsAssignBand(uint32_t khz, const uint32_t *lo, const uint32_t *hi, int nBands)
{
    for (int i = 0; i < nBands; i++)
        if (khz >= lo[i] && khz <= hi[i])
            return i;
    return -1;
}

static int rcPstParseErr(int *lineOut, char *err, size_t cap, int lineNo, const char *msg)
{
    if (lineOut) *lineOut = lineNo;
    if (err && cap) snprintf(err, cap, "%s", msg);
    return 1;
}

/* 解析节目清单纯文本（全量替换语义由调用方实现：所有波段按解析结果重写）。
 * 返回 0=成功（*n=条数，文本顺序）；非 0=失败（errLine 1 基）。 */
static int rcPresetsParse(const char *text, RcPstEntry *out, int cap, int *n,
                          int *errLine, char *err, size_t errCap)
{
    if (!out || !n) return 1;
    *n = 0;
    int lineNo = 0;
    const char *p = text ? text : "";
    while (*p)
    {
        const char *e = strchr(p, '\n');
        size_t L = e ? (size_t)(e - p) : strlen(p);
        lineNo++;
        const char *s = p, *t = p + L;
        while (s < t && (*s == ' ' || *s == '\t' || *s == '\r')) s++;
        while (t > s && (t[-1] == ' ' || t[-1] == '\t' || t[-1] == '\r')) t--;
        if (s < t && *s != '#')
        {
            /* 半角逗号或全角逗号（EF BC 8C）；可省略=无名预置 */
            const char *comma = NULL;
            size_t commaLen = 0;
            for (const char *q = s; q < t; q++)
            {
                if (*q == ',') { comma = q; commaLen = 1; break; }
                if ((unsigned char)q[0] == 0xEF && q + 2 < t &&
                    (unsigned char)q[1] == 0xBC && (unsigned char)q[2] == 0x8C)
                {
                    comma = q;
                    commaLen = 3;
                    break;
                }
            }
            char fb[40];
            size_t fl = comma ? (size_t)(comma - s) : (size_t)(t - s);
            if (fl >= sizeof(fb)) return rcPstParseErr(errLine, err, errCap, lineNo, "频率过长");
            memcpy(fb, s, fl);
            fb[fl] = 0;
            uint32_t khz = 0;
            const char *msg = NULL;
            if (!rcFmParseFreq(fb, &khz, &msg))
                return rcPstParseErr(errLine, err, errCap, lineNo, msg ? msg : "频率无效");
            char nm[RC_CFG_NAME_MAX + 1] = {0};
            if (comma)
            {
                const char *ns = comma + commaLen, *nt = t;
                while (ns < nt && (*ns == ' ' || *ns == '\t')) ns++;
                while (nt > ns && (nt[-1] == ' ' || nt[-1] == '\t')) nt--;
                if (ns < nt)
                {
                    char big[192 + 1];
                    size_t cp = (size_t)(nt - ns);
                    if (cp > sizeof(big) - 1) cp = sizeof(big) - 1;
                    memcpy(big, ns, cp);
                    big[cp] = 0;
                    rcClipUtf8(nm, sizeof(nm), big);
                    if (!rcUtf8NameOk(nm))
                        return rcPstParseErr(errLine, err, errCap, lineNo, "名称含非法字符");
                }
            }
            /* 同频后者覆盖；**保持文本顺序**（槽位序=轮盘序，禁升序重排） */
            int hit = -1;
            for (int i = 0; i < *n; i++)
                if (out[i].khz == khz) { hit = i; break; }
            if (hit >= 0)
            {
                snprintf(out[hit].name, sizeof(out[hit].name), "%s", nm);
                out[hit].line = (uint16_t)lineNo;
            }
            else
            {
                if (*n >= cap) return rcPstParseErr(errLine, err, errCap, lineNo, "条目超过上限");
                out[*n].khz = khz;
                out[*n].line = (uint16_t)lineNo;
                snprintf(out[*n].name, sizeof(out[*n].name), "%s", nm);
                (*n)++;
            }
        }
        if (!e) break;
        p = e + 1;
    }
    return 0;
}
