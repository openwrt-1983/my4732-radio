/**
 * @file DlnaLogic.h
 * @brief DLNA 渲染器纯逻辑核（docs/DLNA音频渲染器方案.md §5.1）
 *
 * 无 Arduino/IDF 依赖，native 单测直接覆盖（test/test_dlna）。
 * 覆盖：SOAPACTION 分派 / XML 提取与转义 / DMR 状态机 / 时长与音量映射 /
 * UDN 推导 / SSDP 应答构造 / SOAP 响应与故障形状（互审 P2-4）。
 * 所有写出函数均为带容量截断的安全拼接，禁止裸 strcpy。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h> /* C 实现文件（.c）需要；C++ 冗余合法 */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>

/* ===== 服务与动作 ===== */
typedef enum DlnaService
{ /* 内联 typedef：C 实现文件裸用类型名 */
    DLNA_SVC_NONE = 0,
    DLNA_SVC_AVTRANSPORT,
    DLNA_SVC_RENDERING_CONTROL,
    DLNA_SVC_CONNECTION_MGR
} DlnaService;

typedef enum DlnaAction
{
    DLNA_A_NONE = 0,
    DLNA_A_SET_URI,
    DLNA_A_PLAY,
    DLNA_A_PAUSE,
    DLNA_A_STOP,
    DLNA_A_GET_TRANSPORT_INFO,
    DLNA_A_GET_POSITION_INFO,
    DLNA_A_GET_MEDIA_INFO,
    DLNA_A_GET_PROTOCOL_INFO,
    DLNA_A_GET_VOLUME,
    DLNA_A_SET_VOLUME,
    DLNA_A_SEEK,        /* §7.9 刀D：REL_TIME 进度拖动 */
    DLNA_A_SET_NEXT_URI /* §7.9 刀D：gapless 预装下一曲（BubbleUPnP/Audirvana/foobar 2.26+） */
} DlnaAction;


/* SOAPACTION 头值形如 "urn:schemas-upnp-org:service:AVTransport:1#SetAVTransportURI"。
 * 解析失败（缺 #/未知服务/未知动作）返回 false。 */
static bool dlnaSoapActionParse(const char *hdr, DlnaService *svc, DlnaAction *act);

/* 服务类型串（描述 XML/响应 envelope 用）；未知返回 NULL */
static const char *dlnaServiceType(DlnaService svc);

/* ===== DMR 状态机（AVTransport，方案 §8-D5 幂等语义） ===== */
typedef enum DmrTransport
{
    DMR_NO_MEDIA_PRESENT = 0,
    DMR_STOPPED,
    DMR_PLAYING,
    DMR_PAUSED_PLAYBACK
} DmrTransport;
typedef enum DmrStatus
{
    DMR_STATUS_OK = 0,
    DMR_STATUS_ERROR
} DmrStatus;

typedef struct DmrState
{
    uint8_t transport; /* DmrTransport */
    uint8_t status;    /* DmrStatus */
} DmrState;


/* UPnP 标准错误码 */
#define DLNA_ERR_INVALID_ACTION 401
#define DLNA_ERR_INVALID_ARGS 402
#define DLNA_ERR_TRANSITION   701
#define DLNA_ERR_ILLEGAL_URI  714
/* §7.9 刀D：Seek 族（Sonos AVTransport 7xx 全表；调研 §7.9.4） */
#define DLNA_ERR_SEEK_MODE    710 /* Seek mode not supported（直播流/未知 Unit） */
#define DLNA_ERR_SEEK_TARGET  711 /* Illegal seek target（解析失败/越界） */

/* §7.9 刀D：Seek 前置门（纯函数，native 覆盖）——返回 UPnP 错误码，0=放行。
 * extActive=false→701（Transition not available：无会话可 seek）；
 * ext 会话在但流不可定位（直播/无时长/服务器无 Range）→710；
 * 目标越界（>max(didlDur,extDur) 双源容差，控制点元数据与库内估算常有秒差）→711；
 * 运行期消费者（netRadioTask seekTo）再验库内真时长——宁拒不误停（互审 P0-2） */
static inline int dlnaSeekGate(bool extActive, bool seekable, uint32_t didlDurSec,
                               uint32_t extDurSec, long targetSec)
{
    if (!extActive)
        return DLNA_ERR_TRANSITION;
    if (targetSec < 0)
        return DLNA_ERR_SEEK_TARGET;
    if (!seekable)
        return DLNA_ERR_SEEK_MODE;
    uint32_t durMax = didlDurSec > extDurSec ? didlDurSec : extDurSec;
    if (durMax == 0 || (uint32_t)targetSec > durMax)
        return DLNA_ERR_SEEK_TARGET;
    return 0;
}

/* 动作应用规则：
 * - NO_MEDIA_PRESENT：SET_URI→STOPPED；PLAY/PAUSE→701；STOP→no-op 成功
 * - STOPPED：SET_URI→STOPPED（状态复位 OK）；PLAY→PLAYING；PAUSE→701；STOP→no-op
 * - PLAYING：SET_URI→STOPPED；PAUSE→PAUSED；STOP→STOPPED；PLAY→no-op
 * - PAUSED_PLAYBACK：SET_URI→STOPPED；PLAY→PLAYING；PAUSE→no-op；STOP→STOPPED
 * 返回 false 时 *errCode 带错误码。SET_URI 总是把 status 复位 OK（新一次尝试）。 */
static bool dlnaDmrApply(DmrState *st, DlnaAction act, int *errCode);

static const char *dlnaTransportStr(uint8_t t); /* NO_MEDIA_PRESENT/STOPPED/PLAYING/PAUSED_PLAYBACK */
static const char *dlnaStatusStr(uint8_t s);    /* OK / ERROR_OCCURRED */

/* ===== 播完等价判定（2026-10-25 DLNA 连播失效修复；真机 dlna_autoplay T1-T4 定案）=====
 * 背景：Audio 库 webfile（Content-Length 直链）播完不发 evt_eof、chunked 无 EOF 机制
 * （四轮真机零 [audio] eof: 行）——正常播完被 NetRadio 探针收尸成 DECODE_FAIL(800ms)
 * /STALL(2s)，reason!=EXT_END_EOF 则 DLNA 层 gapless 转接（条件 reason==EOF&&next）
 * 永不触发，且上报 STOPPED(ERROR_OCCURRED)=App 端连播（QQ音乐每曲重发模式）停摆。
 * 修复：终态到达时若「已播至曲目时长尾沿」→ 视作 EOF（转接+OK 双恢复）。
 * 判据：libEof 直通；时长双源取较大者（保守——DIDL 低报不会提前误判完成，高报/
 * 双零回落 ERROR 走原语义也安全；chunked 无 CL 时库测常为 0、DIDL 是唯一源）；
 * dur>=5 防短值抖动；playSec+3>=dur（3s=进度插值误差+尾帧缓冲余量，T4 实测播完
 * 读数 62s/60s）。 */
static inline bool dlnaEndedAsEof(bool libEof, uint32_t didDur, uint32_t extDur,
                                  uint32_t playSec)
{
    if (libEof)
        return true;
    uint32_t dur = didDur > extDur ? didDur : extDur;
    return dur >= 5 && playSec + 3 >= dur;
}

/* ===== XML 提取与转义 ===== */
/* 找首个 <tag>inner</tag>（容忍 <tag attr="...">）；找到返回 true 并把 inner（去首尾空白）拷 out */
static bool dlnaXmlFindTag(const char *text, const char *tag, char *out, size_t cap);
/* 转义 & < > " ' 五实体；返回写出长度（截断安全） */
static size_t dlnaXmlEscape(const char *in, char *out, size_t cap);
/* 反转义五实体；返回写出长度 */
static size_t dlnaXmlUnescape(const char *in, char *out, size_t cap);

/* ===== DIDL 属性提取（2.23.143 播放页改版） ===== */
/* 在 <tag ... attr="val" ...> 的开标签内提取属性值（text 为整段 XML）。
 * 与 dlnaXmlFindTag（取标签内文）互补——res@duration 是属性不是内文。 */
static bool dlnaXmlFindAttr(const char *text, const char *tag, const char *attr,
                            char *out, size_t cap);
/* "H:MM:SS" → 秒（失败/负值返回 -1）；dlnaFormatRelTime 的逆运算 */
static long dlnaParseRelTime(const char *s);

/* ===== URI 与标题 ===== */
/* http/https 均可（2.23.142 D4 v2 兑现：AudioI2S 走 clientsecure，网收 https 台同路径已真机验证）；≤512B */
static bool dlnaUriOk(const char *uri);
/* URI 末段作标题兜底（%20 不解码，仅取路径末段，剥离查询串） */
static void dlnaTitleFromUri(const char *uri, char *out, size_t cap);

/* ===== 数值映射 ===== */
/* DLNA 音量 0~100 ↔ 全局 0~31，双向 clamp 后线性 */
static int dlnaVolTo31(int v100);
static int dlnaVolTo100(int v31);

/* 相对时长 "H:MM:SS"（H 不限宽）；sec<0 按 0 */
static void dlnaFormatRelTime(long sec, char *out, size_t cap);

/* ===== UDN（MAC 确定性推导，重启稳定；out ≥ 48B） ===== */
static void dlnaUdnFromMac(const uint8_t mac[6], char *out, size_t cap);

/* ===== SSDP ===== */
/* M-SEARCH 查询是否命中"应答全部"（ssdp:all 不分大小写比较） */
static bool dlnaSsdpWantsAll(const char *querySt);
/* 查询 ST 与本机声明 ST 精确匹配（大小写敏感，UPnP 规范口径） */
static bool dlnaSsdpStEq(const char *querySt, const char *ourSt);
/* 构造 M-SEARCH 单播应答（含尾空行）；返回长度，cap 不足返回 0 */
static size_t dlnaSsdpReply(const char *ourSt, const char *usn, const char *location,
                     char *out, size_t cap);
/* NOTIFY alive / byebye 报文体（NT/NTS/USN，不含 IP/UDP 层） */
static size_t dlnaSsdpNotify(bool alive, const char *nt, const char *usn,
                      const char *location, char *out, size_t cap);

/* ===== SOAP 响应形状（互审 P2-4：无出参动作也要空响应元素） ===== */
static size_t dlnaSoapResponse(DlnaService svc, const char *actionLocalName,
                        const char *innerXml, char *out, size_t cap);
/* HTTP 500 的 XML 故障体（仅 Body 内片段由调用方包 envelope？否——整 envelope） */
static size_t dlnaSoapFault(int errCode, const char *desc, char *out, size_t cap);

/* ===== 内部工具（导出供测试） ===== */
/* HTTP 报文头值提取（2.23.138 从 dlna_http.c 提纯入测面）：头名大小写不敏感、
 * CRLF 行首锚定（name: 前一字符必须 \n——137 的 p[-2] 笔误使 SOAPACTION/
 * CONTENT-LENGTH 恒提取失败=投送恒 500+body 不等收齐）。找不到返回 false。 */
/* GENA LastChange 事件体（2.23.139 D1）：产出已转义、可直接嵌 propertyset 的
 * LastChange 值。svc=0->AVTransport(TransportState+URI)，1->RC(Volume)。
 */
static size_t dlnaXmlLastChange(int svc, uint8_t transport, const char *uriEsc,
                                int vol100, uint32_t durSec, const char *transportActions,
                                char *out, size_t cap);
/* propertyset 信封：把已转义 LastChange 包成完整 NOTIFY 体 */
static size_t dlnaXmlPropertySet(const char *lastChangeEscaped, char *out, size_t cap);
static bool dlnaHeaderFind(const char *head, const char *name, char *out, size_t cap);
/* 安全拼接：始终 NUL 收尾，返回写出长度（不含 NUL） */
static size_t dlnaAppend(char *out, size_t cap, size_t pos, const char *src);

/* ---------- 实现 ---------- */
#ifndef DLNA_LOGIC_IMPL

/* 服务类型串 */
static const char *const k_svcTypes[] = {
    NULL,
    "urn:schemas-upnp-org:service:AVTransport:1",
    "urn:schemas-upnp-org:service:RenderingControl:1",
    "urn:schemas-upnp-org:service:ConnectionManager:1"
};

const char *dlnaServiceType(DlnaService svc)
{
    int i = (int)svc;
    if (i <= 0 || i >= (int)(sizeof(k_svcTypes) / sizeof(k_svcTypes[0])))
        return NULL;
    return k_svcTypes[i];
}

static bool dlnaHasSuffix(const char *s, const char *suffix)
{
    size_t ls = strlen(s), lf = strlen(suffix);
    return ls >= lf && strcmp(s + ls - lf, suffix) == 0;
}

static DlnaService dlnaSvcFromUrn(const char *urn, size_t len)
{
    /* urn 形如 urn:schemas-upnp-org:service:AVTransport:1 */
    if (len > 63)
        return DLNA_SVC_NONE;
    char buf[64];
    memcpy(buf, urn, len);
    buf[len] = 0;
    if (strstr(buf, ":service:AVTransport:") && dlnaHasSuffix(buf, ":1"))
        return DLNA_SVC_AVTRANSPORT;
    if (strstr(buf, ":service:RenderingControl:") && dlnaHasSuffix(buf, ":1"))
        return DLNA_SVC_RENDERING_CONTROL;
    if (strstr(buf, ":service:ConnectionManager:") && (dlnaHasSuffix(buf, ":1") || dlnaHasSuffix(buf, ":2") || dlnaHasSuffix(buf, ":3")))
        return DLNA_SVC_CONNECTION_MGR;
    return DLNA_SVC_NONE;
}

static DlnaAction dlnaActFromName(const char *name)
{
    static const struct
    {
        const char *n;
        DlnaAction a;
    } tbl[] = {
        {"SetAVTransportURI", DLNA_A_SET_URI},
        {"Play", DLNA_A_PLAY},
        {"Pause", DLNA_A_PAUSE},
        {"Stop", DLNA_A_STOP},
        {"GetTransportInfo", DLNA_A_GET_TRANSPORT_INFO},
        {"GetPositionInfo", DLNA_A_GET_POSITION_INFO},
        {"GetMediaInfo", DLNA_A_GET_MEDIA_INFO},
        {"GetProtocolInfo", DLNA_A_GET_PROTOCOL_INFO},
        {"GetVolume", DLNA_A_GET_VOLUME},
        {"SetVolume", DLNA_A_SET_VOLUME},
        {"Seek", DLNA_A_SEEK},                     /* §7.9 刀D */
        {"SetNextAVTransportURI", DLNA_A_SET_NEXT_URI}, /* §7.9 刀D */
    };
    for (size_t i = 0; i < sizeof(tbl) / sizeof(tbl[0]); i++)
        if (strcmp(tbl[i].n, name) == 0)
            return tbl[i].a;
    return DLNA_A_NONE;
}

static bool dlnaSoapActionParse(const char *hdr, DlnaService *svc, DlnaAction *act)
{
    if (!hdr || !svc || !act)
        return false;
    /* UPnP 规范形态带双引号：SOAPACTION: "urn:...#Action"（BubbleUPnP/VLC 实发；
     * 2.23.137 修复：不剥引号=服务解析恒败=真机投送即断开）。栈副本上剥离。 */
    while (*hdr == ' ' || *hdr == '\t' || *hdr == '"')
        hdr++;
    char buf[128];
    size_t hl = strlen(hdr);
    if (hl >= sizeof(buf))
        return false;
    memcpy(buf, hdr, hl + 1);
    while (hl > 0 && (buf[hl - 1] == ' ' || buf[hl - 1] == '\t' || buf[hl - 1] == '"' ||
                      buf[hl - 1] == '\r' || buf[hl - 1] == '\n'))
        buf[--hl] = 0;
    const char *hash = strchr(buf, '#');
    if (!hash || hash == buf)
        return false;
    DlnaService s = dlnaSvcFromUrn(buf, (size_t)(hash - buf));
    if (s == DLNA_SVC_NONE)
        return false;
    DlnaAction a = dlnaActFromName(hash + 1);
    if (a == DLNA_A_NONE)
        return false;
    *svc = s;
    *act = a;
    return true;
}

static bool dlnaDmrApply(DmrState *st, DlnaAction act, int *errCode)
{
    if (!st)
        return false;
    int dummy = 0;
    int *err = errCode ? errCode : &dummy;
    *err = 0;
    switch (st->transport)
    {
    case DMR_NO_MEDIA_PRESENT:
        if (act == DLNA_A_SET_URI)
        {
            st->transport = DMR_STOPPED;
            st->status = DMR_STATUS_OK;
            return true;
        }
        if (act == DLNA_A_PLAY || act == DLNA_A_PAUSE)
        {
            *err = DLNA_ERR_TRANSITION;
            return false;
        }
        return true; /* STOP：no-op 成功 */
    case DMR_STOPPED:
        if (act == DLNA_A_SET_URI)
        {
            st->status = DMR_STATUS_OK;
            return true;
        }
        if (act == DLNA_A_PLAY)
        {
            st->transport = DMR_PLAYING;
            return true;
        }
        if (act == DLNA_A_PAUSE)
        {
            *err = DLNA_ERR_TRANSITION;
            return false;
        }
        return true; /* STOP：no-op */
    case DMR_PLAYING:
        if (act == DLNA_A_SET_URI || act == DLNA_A_STOP)
        {
            st->transport = DMR_STOPPED;
            return true;
        }
        if (act == DLNA_A_PAUSE)
        {
            st->transport = DMR_PAUSED_PLAYBACK;
            return true;
        }
        return true; /* PLAY：no-op */
    case DMR_PAUSED_PLAYBACK:
        if (act == DLNA_A_SET_URI || act == DLNA_A_STOP)
        {
            st->transport = DMR_STOPPED;
            return true;
        }
        if (act == DLNA_A_PLAY)
        {
            st->transport = DMR_PLAYING;
            return true;
        }
        return true; /* PAUSE：no-op */
    default:
        *err = DLNA_ERR_INVALID_ARGS;
        return false;
    }
}

const char *dlnaTransportStr(uint8_t t)
{
    switch (t)
    {
    case DMR_NO_MEDIA_PRESENT:
        return "NO_MEDIA_PRESENT";
    case DMR_STOPPED:
        return "STOPPED";
    case DMR_PLAYING:
        return "PLAYING";
    case DMR_PAUSED_PLAYBACK:
        return "PAUSED_PLAYBACK";
    default:
        return "NO_MEDIA_PRESENT";
    }
}

const char *dlnaStatusStr(uint8_t s)
{
    return s == DMR_STATUS_ERROR ? "ERROR_OCCURRED" : "OK";
}

static bool dlnaXmlFindTag(const char *text, const char *tag, char *out, size_t cap)
{
    if (!text || !tag || !out || cap == 0)
        return false;
    /* 定位 "<tag" 后跟 '>' 或空白（容忍属性） */
    size_t tl = strlen(tag);
    const char *p = text;
    for (;;)
    {
        p = strstr(p, tag);
        if (!p)
            return false;
        /* 命中段须是完整标签名（前有 '<'，后跟 '>' / 空白 / '/'） */
        if (p > text && p[-1] == '<' &&
            (p[tl] == '>' || p[tl] == ' ' || p[tl] == '\t' || p[tl] == '\r' || p[tl] == '\n'))
        {
            const char *gt = strchr(p + tl, '>');
            if (!gt)
                return false;
            const char *inner = gt + 1;
            char close[80];
            if (tl + 3 >= sizeof(close))
                return false;
            close[0] = '<';
            close[1] = '/';
            memcpy(close + 2, tag, tl);
            close[2 + tl] = '>';
            close[3 + tl] = 0;
            const char *end = strstr(inner, close);
            if (!end)
                return false;
            /* 去首尾空白 */
            while (inner < end && (*inner == ' ' || *inner == '\t' || *inner == '\r' || *inner == '\n'))
                inner++;
            while (end > inner && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n'))
                end--;
            size_t n = (size_t)(end - inner);
            if (n >= cap)
                n = cap - 1;
            memcpy(out, inner, n);
            out[n] = 0;
            return true;
        }
        p += tl; /* 跳过本处继续找（防止子串误命中死循环） */
    }
}

static size_t dlnaXmlEscape(const char *in, char *out, size_t cap)
{
    if (!out || cap == 0)
        return 0;
    size_t o = 0;
    if (!in)
    {
        out[0] = 0;
        return 0;
    }
    for (const char *p = in; *p; p++)
    {
        const char *rep = NULL;
        char one[2] = {*p, 0};
        switch (*p)
        {
        case '&':
            rep = "&amp;";
            break;
        case '<':
            rep = "&lt;";
            break;
        case '>':
            rep = "&gt;";
            break;
        case '"':
            rep = "&quot;";
            break;
        case '\'':
            rep = "&apos;";
            break;
        default:
            rep = one;
            break;
        }
        o = dlnaAppend(out, cap, o, rep);
    }
    out[o < cap ? o : cap - 1] = 0;
    return o < cap ? o : cap - 1;
}

static size_t dlnaXmlUnescape(const char *in, char *out, size_t cap)
{
    if (!out || cap == 0)
        return 0;
    if (!in)
    {
        out[0] = 0;
        return 0;
    }
    size_t o = 0;
    for (const char *p = in; *p;)
    {
        char ch = 0;
        if (p[0] == '&')
        {
            if (strncmp(p, "&amp;", 5) == 0) { ch = '&'; p += 5; }
            else if (strncmp(p, "&lt;", 4) == 0) { ch = '<'; p += 4; }
            else if (strncmp(p, "&gt;", 4) == 0) { ch = '>'; p += 4; }
            else if (strncmp(p, "&quot;", 6) == 0) { ch = '"'; p += 6; }
            else if (strncmp(p, "&apos;", 6) == 0) { ch = '\''; p += 6; }
            else { ch = *p++; }
        }
        else
            ch = *p++;
        if (o + 1 < cap)
            out[o++] = ch;
    }
    out[o < cap ? o : cap - 1] = 0;
    return o;
}

static bool dlnaXmlFindAttr(const char *text, const char *tag, const char *attr,
                     char *out, size_t cap)
{
    if (!text || !tag || !attr || !out || cap == 0)
        return false;
    size_t tl = strlen(tag);
    const char *p = text;
    for (;;)
    {
        p = strstr(p, tag);
        if (!p)
            return false;
        if (p > text && p[-1] == '<' &&
            (p[tl] == '>' || p[tl] == ' ' || p[tl] == '\t' || p[tl] == '\r' || p[tl] == '\n'))
        {
            const char *gt = strchr(p + tl, '>');
            if (!gt)
                return false;
            /* 开标签内找 attr="（含可选命名空间前缀，如 upnp:albumArtURI 搜 albumArtURI） */
            const char *a = p + tl;
            size_t al = strlen(attr);
            while (a < gt)
            {
                a = strstr(a, attr);
                if (!a || a >= gt)
                    return false;
                /* 属性名边界：前一字符是空白且后随 '='（容忍空格） */
                const char *q = a + al;
                while (*q == ' ')
                    q++;
                if (a > p + tl && (a[-1] == ' ' || a[-1] == '\t' || a[-1] == '\n') && *q == '=')
                {
                    q++; /* '=' */
                    char quote = *q;
                    if (quote != '"' && quote != '\'')
                        return false;
                    q++;
                    const char *vend = strchr(q, quote);
                    if (!vend || vend > gt)
                        return false;
                    size_t n = (size_t)(vend - q);
                    if (n >= cap)
                        n = cap - 1;
                    memcpy(out, q, n);
                    out[n] = 0;
                    return true;
                }
                a += al;
            }
            return false;
        }
        p += tl;
    }
}

static long dlnaParseRelTime(const char *s)
{
    if (!s || !*s)
        return -1;
    long h = 0, m = 0, sec = 0;
    /* 容忍 H:MM:SS / MM:SS，尾随小数（.000）丢弃 */
    char buf[32];
    size_t n = strlen(s);
    if (n >= sizeof(buf))
        return -1;
    memcpy(buf, s, n + 1);
    char *dot = strchr(buf, '.');
    if (dot)
        *dot = 0;
    int parts = 0;
    long v[3] = {0, 0, 0};
    char *tok = buf; /* 手写分割（strtok_r 是 POSIX 扩展，native/固件两端不依赖） */
    while (tok && parts < 3)
    {
        char *colon = strchr(tok, ':');
        if (colon)
            *colon = 0;
        if (*tok < '0' || *tok > '9')
            return -1;
        v[parts++] = atol(tok);
        tok = colon ? colon + 1 : NULL;
    }
    if (parts == 3) { h = v[0]; m = v[1]; sec = v[2]; }
    else if (parts == 2) { m = v[0]; sec = v[1]; }
    else if (parts == 1) { sec = v[0]; }
    else
        return -1;
    if (m < 0 || m > 59 || sec < 0 || sec > 59)
        return -1;
    return h * 3600 + m * 60 + sec;
}

/* §7.9 刀D（互审 P1-7）：DIDL 元数据统一解析——先把转义内文还原再找标签。规范
 * 控制点发 &lt;DIDL-Lite&gt; 转义形态，dlnaXmlFindTag 要求命中段前有 '<'，对转义
 * 形态恒不命中（s_artist/s_album/s_didDurSec 对规范端从未生效，ID3 兜底掩盖至今；
 * 仅 CDATA/不转义的宽松端碰巧可用）。原地 unescape 安全：产出恒不长于输入。
 * title/artist/album 为 0 容量或字段缺失时只清零不写；durSec 仅在解析成功且 >0 写 */
static void dlnaDidlParse(char *meta, size_t metaCap, char *title, size_t tcap,
                          char *artist, size_t acap, char *album, size_t bcap,
                          uint32_t *durSec)
{
    if (!meta || metaCap == 0)
        return;
    dlnaXmlUnescape(meta, meta, metaCap);
    char raw[128];
    if (title && tcap)
    {
        if (dlnaXmlFindTag(meta, "dc:title", raw, sizeof(raw)))
            dlnaXmlUnescape(raw, title, tcap);
        else
            title[0] = 0;
    }
    if (artist && acap)
    {
        if (dlnaXmlFindTag(meta, "upnp:artist", raw, sizeof(raw)) ||
            dlnaXmlFindTag(meta, "dc:creator", raw, sizeof(raw)))
            dlnaXmlUnescape(raw, artist, acap);
        else
            artist[0] = 0;
    }
    if (album && bcap)
    {
        if (dlnaXmlFindTag(meta, "upnp:album", raw, sizeof(raw)))
            dlnaXmlUnescape(raw, album, bcap);
        else
            album[0] = 0;
    }
    if (durSec)
    {
        char dur[24];
        if (dlnaXmlFindAttr(meta, "res", "duration", dur, sizeof(dur)))
        {
            long sec = dlnaParseRelTime(dur);
            if (sec > 0)
                *durSec = (uint32_t)sec;
        }
    }
}

bool dlnaUriOk(const char *uri)
{
    if (!uri)
        return false;
    size_t n = strlen(uri);
    if (n < 8 || n > 512)
        return false;
    return strncmp(uri, "http://", 7) == 0 || strncmp(uri, "https://", 8) == 0;
}

static void dlnaTitleFromUri(const char *uri, char *out, size_t cap)
{
    if (!out || cap == 0)
        return;
    out[0] = 0;
    if (!uri)
        return;
    const char *q = strchr(uri, '?');
    size_t n = q ? (size_t)(q - uri) : strlen(uri);
    if (n > 0 && uri[n - 1] == '/')
        n--; /* 剥尾斜杠：目录式 URI 不产生 "host/" 怪标题 */
    size_t last = 0;
    for (size_t i = 0; i < n; i++)
        if (uri[i] == '/' && i + 1 < n)
            last = i + 1;
    size_t len = n - last;
    if (len >= cap)
        len = cap - 1;
    memcpy(out, uri + last, len);
    out[len] = 0;
}

int dlnaVolTo31(int v100)
{
    if (v100 < 0)
        v100 = 0;
    if (v100 > 100)
        v100 = 100;
    return (v100 * 31) / 100;
}

int dlnaVolTo100(int v31)
{
    if (v31 < 0)
        v31 = 0;
    if (v31 > 31)
        v31 = 31;
    return (v31 * 100) / 31;
}

static void dlnaFormatRelTime(long sec, char *out, size_t cap)
{
    if (!out || cap == 0)
        return;
    if (sec < 0)
        sec = 0;
    long h = sec / 3600;
    long m = (sec % 3600) / 60;
    long s = sec % 60;
    snprintf(out, cap, "%ld:%02ld:%02ld", h, m, s);
}

static void dlnaUdnFromMac(const uint8_t mac[6], char *out, size_t cap)
{
    if (!out || cap == 0)
        return;
    if (!mac)
    {
        snprintf(out, cap, "uuid:94732f4d-a04d-4000-8000-000000000000");
        return;
    }
    snprintf(out, cap,
             "uuid:94732f4d-a04d-4000-8000-%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

static bool dlnaSsdpWantsAll(const char *querySt)
{
    return querySt && strcmp(querySt, "ssdp:all") == 0;
}

static bool dlnaSsdpStEq(const char *querySt, const char *ourSt)
{
    return querySt && ourSt && strcmp(querySt, ourSt) == 0;
}

static size_t dlnaXmlLastChange(int svc, uint8_t transport, const char *uriEsc,
                                int vol100, uint32_t durSec, const char *transportActions,
                                char *out, size_t cap)
{
    if (!out || cap == 0)
        return 0;
    size_t o = 0;
    if (svc == 0)
    {
        o = dlnaAppend(out, cap, o,
                       "&lt;Event xmlns=\"urn:schemas-upnp-org:metadata-1-0/AVTransport/\"&gt;"
                       "&lt;InstanceID val=\"0\"&gt;"
                       "&lt;TransportState val=\"");
        o = dlnaAppend(out, cap, o, dlnaTransportStr(transport));
        o = dlnaAppend(out, cap, o, "\"/&gt;");
        /* §7.9 刀D（互审 P1-3/D4）：时长>0 附 CurrentTrackDuration（调研实锤「时长
         * 只出现在轮询里会让部分 App 进度条上限为 0」）；transportActions 非 NULL
         * 附 CurrentTransportActions（App 据此亮/灰按钮，Seek 能力可见性） */
        if (durSec > 0)
        {
            char dur[24];
            dlnaFormatRelTime((long)durSec, dur, sizeof(dur));
            o = dlnaAppend(out, cap, o, "&lt;CurrentTrackDuration val=\"");
            o = dlnaAppend(out, cap, o, dur);
            o = dlnaAppend(out, cap, o, "\"/&gt;");
        }
        if (transportActions && transportActions[0])
        {
            o = dlnaAppend(out, cap, o, "&lt;CurrentTransportActions val=\"");
            o = dlnaAppend(out, cap, o, transportActions);
            o = dlnaAppend(out, cap, o, "\"/&gt;");
        }
        if (uriEsc && uriEsc[0])
        {
            /* 码审 P2-13：CurrentTrackURI 与 AVTransportURI 同发（部分控制点按
             * CurrentTrackURI 绑定元数据；单曲渲染器两值恒同） */
            o = dlnaAppend(out, cap, o, "&lt;CurrentTrackURI val=\"");
            o = dlnaAppend(out, cap, o, uriEsc);
            o = dlnaAppend(out, cap, o, "\"/&gt;");
            o = dlnaAppend(out, cap, o, "&lt;AVTransportURI val=\"");
            o = dlnaAppend(out, cap, o, uriEsc);
            o = dlnaAppend(out, cap, o, "\"/&gt;");
        }
        o = dlnaAppend(out, cap, o, "&lt;/InstanceID&gt;&lt;/Event&gt;");
    }
    else
    {
        char num[12];
        snprintf(num, sizeof(num), "%d", vol100 < 0 ? 0 : vol100 > 100 ? 100 : vol100);
        o = dlnaAppend(out, cap, o,
                       "&lt;Event xmlns=\"urn:schemas-upnp-org:metadata-1-0/RenderingControl/\"&gt;"
                       "&lt;InstanceID val=\"0\"&gt;"
                       "&lt;Volume channel=\"Master\" val=\"");
        o = dlnaAppend(out, cap, o, num);
        o = dlnaAppend(out, cap, o, "\"/&gt;&lt;/InstanceID&gt;&lt;/Event&gt;");
    }
    out[o < cap ? o : cap - 1] = 0;
    return o;
}

static size_t dlnaXmlPropertySet(const char *lastChangeEscaped, char *out, size_t cap)
{
    if (!out || cap == 0 || !lastChangeEscaped)
        return 0;
    size_t o = 0;
    o = dlnaAppend(out, cap, o,
                   "<?xml version=\"1.0\"?>"
                   "<e:propertyset xmlns:e=\"urn:schemas-upnp-org:event-1-0\">"
                   "<e:property><LastChange>");
    o = dlnaAppend(out, cap, o, lastChangeEscaped);
    o = dlnaAppend(out, cap, o, "</LastChange></e:property></e:propertyset>");
    out[o < cap ? o : cap - 1] = 0;
    return o;
}

static bool dlnaHeaderFind(const char *head, const char *name, char *out, size_t cap)
{
    if (!head || !name || !out || cap == 0)
        return false;
    size_t nl = strlen(name);
    if (!nl)
        return false;
    /* 2.23.138 复现器实锤：候选发现不能用 strstr（区分大小写→大写 HOST 查 Host 漏）；
     * 改逐字符 ci 扫描 + 行首锚（CRLF 报文 name: 前一字符必须 \n） */
    for (const char *q = head; *q; q++)
    {
        if (q != head && q[-1] != '\n')
            continue; /* 行首锚 */
        size_t i = 0;
        while (i < nl && tolower((unsigned char)q[i]) == tolower((unsigned char)name[i]))
            i++;
        if (i < nl || q[nl] != ':')
            continue;
        q += nl + 1;
        while (*q == ' ' || *q == '\t')
            q++;
        size_t o = 0;
        while (*q && *q != '\r' && *q != '\n' && o + 1 < cap)
            out[o++] = *q++;
        out[o] = 0;
        return true;
    }
    return false;
}

static size_t dlnaAppend(char *out, size_t cap, size_t pos, const char *src)
{
    if (!out || cap == 0 || !src)
        return pos;
    size_t sl = strlen(src);
    if (pos >= cap - 1)
        return pos;
    size_t room = cap - 1 - pos;
    if (sl > room)
        sl = room;
    memcpy(out + pos, src, sl);
    out[pos + sl] = 0; /* 截断/满也保 C 串终结（test_append_truncation 契约；缺此行
                        * SOAP 拼接可带出未初始化栈字节，native 336 实锤 \xB1\x07） */
    return pos + sl;
}

static const char *const k_ssdpHead =
    "HTTP/1.1 200 OK\r\n"
    "CACHE-CONTROL: max-age=1800\r\n"
    "EXT:\r\n"
    "LOCATION: %s\r\n"
    "SERVER: My4732Radio/2.23 UPnP/1.0 DLNADOC/1.50\r\n"
    "ST: %s\r\n"
    "USN: %s\r\n"
    "\r\n";

static size_t dlnaSsdpReply(const char *ourSt, const char *usn, const char *location,
                     char *out, size_t cap)
{
    if (!out || cap == 0 || !ourSt || !usn || !location)
        return 0;
    int n = snprintf(out, cap, k_ssdpHead, location, ourSt, usn);
    if (n < 0 || (size_t)n >= cap)
        return 0;
    return (size_t)n;
}

static size_t dlnaSsdpNotify(bool alive, const char *nt, const char *usn,
                      const char *location, char *out, size_t cap)
{
    if (!out || cap == 0 || !nt || !usn || !location)
        return 0;
    const char *host = "239.255.255.250:1900";
    const char *nts = alive ? "ssdp:alive" : "ssdp:byebye";
    int n = snprintf(out, cap,
                     "NOTIFY * HTTP/1.1\r\n"
                     "HOST: %s\r\n"
                     "CACHE-CONTROL: max-age=1800\r\n"
                     "LOCATION: %s\r\n"
                     "NT: %s\r\n"
                     "NTS: %s\r\n"
                     "SERVER: My4732Radio/2.23 UPnP/1.0 DLNADOC/1.50\r\n"
                     "USN: %s\r\n"
                     "\r\n",
                     host, location, nt, nts, usn);
    if (n < 0 || (size_t)n >= cap)
        return 0;
    return (size_t)n;
}

static size_t dlnaSoapResponse(DlnaService svc, const char *actionLocalName,
                        const char *innerXml, char *out, size_t cap)
{
    if (!out || cap == 0 || !actionLocalName)
        return 0;
    const char *st = dlnaServiceType(svc);
    if (!st)
        return 0;
    size_t o = 0;
    o = dlnaAppend(out, cap, o,
                   "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                   "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                   "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
                   "<s:Body><u:");
    o = dlnaAppend(out, cap, o, actionLocalName);
    o = dlnaAppend(out, cap, o, "Response xmlns:u=\"");
    o = dlnaAppend(out, cap, o, st);
    o = dlnaAppend(out, cap, o, "\">");
    if (innerXml)
        o = dlnaAppend(out, cap, o, innerXml);
    o = dlnaAppend(out, cap, o, "</u:");
    o = dlnaAppend(out, cap, o, actionLocalName);
    o = dlnaAppend(out, cap, o, "Response></s:Body></s:Envelope>");
    out[o < cap ? o : cap - 1] = 0;
    return o;
}

static size_t dlnaSoapFault(int errCode, const char *desc, char *out, size_t cap)
{
    if (!out || cap == 0)
        return 0;
    size_t o = 0;
    char num[16];
    snprintf(num, sizeof(num), "%d", errCode);
    o = dlnaAppend(out, cap, o,
                   "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                   "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                   "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
                   "<s:Body><s:Fault>"
                   "<faultcode>s:Client</faultcode>"
                   "<faultstring>UPnPError</faultstring>"
                   "<detail><UPnPError xmlns=\"urn:schemas-upnp-org:control-1-0\">"
                   "<errorCode>");
    o = dlnaAppend(out, cap, o, num);
    o = dlnaAppend(out, cap, o, "</errorCode><errorDescription>");
    o = dlnaAppend(out, cap, o, desc ? desc : "");
    o = dlnaAppend(out, cap, o,
                   "</errorDescription></UPnPError></detail>"
                   "</s:Fault></s:Body></s:Envelope>");
    out[o < cap ? o : cap - 1] = 0;
    return o;
}

#endif /* DLNA_LOGIC_IMPL */
