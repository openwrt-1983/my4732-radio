/**
 * @file dlna_ssdp.c
 * @brief SSDP 发现实现（lwip BSD socket 垫片；非阻塞+短轮询，见 §11.1 铁律）
 */
#include "LogGate.h" /* 2.26.13 global log gate */
#include "dlna_ssdp.h"
#include "../DlnaLogic.h"

#include "lwip/sockets.h"
#include <fcntl.h>
#include <errno.h>
#include <ctype.h>
#include <string.h>
#include <stdio.h>

/* 大小写不敏感子串查找（strcasestr 是 GNU 扩展，native/固件两端不可依赖） */
static const char *ci_strstr(const char *hay, const char *needle)
{
    if (!hay || !needle)
        return NULL;
    size_t nl = strlen(needle);
    if (!nl)
        return hay;
    for (; *hay; hay++)
    {
        size_t i = 0;
        while (i < nl && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i]))
            i++;
        if (i == nl)
            return hay;
    }
    return NULL;
}

/* 本机声明目标（应答/NOTIFY 共用）：rootdevice + uuid + 1 设备型 + 3 服务型 */
static const char *const k_targets[] = {
    "upnp:rootdevice",
    NULL, /* uuid:<udn> 运行期拼 */
    "urn:schemas-upnp-org:device:MediaRenderer:1",
    "urn:schemas-upnp-org:service:AVTransport:1",
    "urn:schemas-upnp-org:service:RenderingControl:1",
    "urn:schemas-upnp-org:service:ConnectionManager:1",
};
#define DLNA_TARGET_N 6

/* USN 规则：rootdevice/设备型/服务型 = uuid::<st>；uuid 型 = uuid 本身 */
static void usnFor(const char *udn, const char *st, char *out, size_t cap)
{
    if (strncmp(st, "uuid:", 5) == 0)
        snprintf(out, cap, "%s", udn);
    else
        snprintf(out, cap, "%s::%s", udn, st);
}

static void targetAt(const char *udn, int i, char *out, size_t cap)
{
    if (i == 1)
        snprintf(out, cap, "%s", udn);
    else
        snprintf(out, cap, "%s", k_targets[i]);
}

bool dlnaSsdpOpen(DlnaSsdp *s, const char **errStage)
{
    *errStage = NULL;
    if (!s)
        return false;
    s->sock = -1;
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0)
    {
        *errStage = "ssdp-socket";
        return false;
    }
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(DLNA_SSDP_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0)
    {
        close(fd);
        *errStage = "ssdp-bind";
        return false;
    }
    struct ip_mreq mreq;
    memset(&mreq, 0, sizeof(mreq));
    mreq.imr_multiaddr.s_addr = inet_addr("239.255.255.250");
    mreq.imr_interface.s_addr = htonl(INADDR_ANY);
    if (setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) < 0)
    {
        close(fd);
        *errStage = "ssdp-igmp";
        return false;
    }
    unsigned ttl = 2;
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    /* 非阻塞（§11.1：唯一存活模式） */
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0)
        fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    s->sock = fd;
    return true;
}

/* 头值提取（不区分大小写找 "name:"，返回去首尾空白的值；找不到 NULL） */
static const char *hdrVal(const char *msg, const char *name, char *out, size_t cap)
{
    size_t nl = strlen(name);
    const char *p = msg;
    while ((p = ci_strstr(p, name)) != NULL)
    {
        if ((p == msg || p[-1] == '\n') && p[nl] == ':')
        {
            p += nl + 1;
            while (*p == ' ' || *p == '\t')
                p++;
            size_t i = 0;
            while (*p && *p != '\r' && *p != '\n' && i + 1 < cap)
                out[i++] = *p++;
            out[i] = 0;
            return out;
        }
        p += nl;
    }
    return NULL;
}

static uint32_t ssdpReplyN = 0; /* §7.15 刀4 取证：应答发出计数（poll 限频打印） */

static void sendReply(DlnaSsdp *s, const struct sockaddr_in *dst,
                      const char *st, const char *usn, const char *location)
{
    char buf[512];
    size_t n = dlnaSsdpReply(st, usn, location, buf, sizeof(buf));
    if (n)
    {
        int sn = sendto(s->sock, buf, n, 0, (const struct sockaddr *)dst, sizeof(*dst));
        if (sn >= 0)
            ssdpReplyN++; /* §7.15 刀4 取证：sendto 成功才计（ENOBUFS 不计） */
    }
}

void dlnaSsdpPoll(DlnaSsdp *s, const char *udn, const char *location)
{
    if (!s || s->sock < 0)
        return;
    for (int burst = 0; burst < 4; burst++) /* 单拍最多处理 4 包，防风暴占死轮询 */
    {
        struct sockaddr_in src;
        socklen_t slen = sizeof(src);
        int n = recvfrom(s->sock, s->rx, sizeof(s->rx) - 1, MSG_DONTWAIT,
                         (struct sockaddr *)&src, &slen);
        if (n < 0)
        {
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                return; /* 就地判读：本拍无包 */
            return;     /* 其他错误丢包不致命 */
        }
        if (n < 8)
            continue;
        s->rx[n] = 0;
        /* §7.15 刀4 取证（「手机看不到 DLNA」）：SSDP 收发三计数——rx 总包/
         * M-SEARCH 识别/应答发出，10s 限频打点。区分「组播收不到（AP snooping/
         * membership 失效）」vs「收到不应答（sendReply 失败）」。 */
        {
            static uint32_t rxN = 0, msN = 0, lastLog = 0;
            uint32_t now = xTaskGetTickCount() * portTICK_PERIOD_MS;
            rxN++;
            int isMs = (strncmp(s->rx, "M-SEARCH", 8) == 0);
            if (isMs)
                msN++;
            if (lastLog == 0 || now - lastLog > 10000)
            {
                LOG_CPRINTF("[dlna] ssdp rx=%u msearch=%u reply=%u\n",
                       (unsigned)rxN, (unsigned)msN, (unsigned)ssdpReplyN);
                rxN = msN = 0;
                ssdpReplyN = 0;
                lastLog = now;
            }
            if (!isMs)
                continue; /* 非 M-SEARCH（多播组里也可能收到他人 NOTIFY）不回 */
        }
        char st[128];
        if (!hdrVal(s->rx, "ST", st, sizeof(st)))
            continue;
        char usn[160];
        bool all = dlnaSsdpWantsAll(st);
        for (int i = 0; i < DLNA_TARGET_N; i++)
        {
            char tgt[96];
            targetAt(udn, i, tgt, sizeof(tgt));
            if (all || dlnaSsdpStEq(st, tgt))
            {
                usnFor(udn, tgt, usn, sizeof(usn));
                sendReply(s, &src, tgt, usn, location);
                if (!all)
                    break; /* 精确查询只回一条 */
            }
        }
    }
}

void dlnaSsdpNotifyAll(DlnaSsdp *s, bool alive, const char *udn, const char *location)
{
    if (!s || s->sock < 0)
        return;
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(DLNA_SSDP_PORT);
    dst.sin_addr.s_addr = inet_addr("239.255.255.250");
    char buf[512];
    for (int i = 0; i < DLNA_TARGET_N; i++)
    {
        char tgt[96], usn[160];
        targetAt(udn, i, tgt, sizeof(tgt));
        usnFor(udn, tgt, usn, sizeof(usn));
        size_t n = dlnaSsdpNotify(alive, tgt, usn, location, buf, sizeof(buf));
        if (n)
            sendto(s->sock, buf, n, 0, (const struct sockaddr *)&dst, sizeof(dst));
    }
}

void dlnaSsdpClose(DlnaSsdp *s)
{
    if (!s || s->sock < 0)
        return;
    /* 离组+关闭（byebye 报文由调用方在 close 前发） */
    struct ip_mreq mreq;
    memset(&mreq, 0, sizeof(mreq));
    mreq.imr_multiaddr.s_addr = inet_addr("239.255.255.250");
    mreq.imr_interface.s_addr = htonl(INADDR_ANY);
    setsockopt(s->sock, IPPROTO_IP, IP_DROP_MEMBERSHIP, &mreq, sizeof(mreq));
    close(s->sock);
    s->sock = -1;
}
