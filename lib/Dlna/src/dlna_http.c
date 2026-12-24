/**
 * @file dlna_http.c
 * @brief SOAP/描述 HTTP 控制服务器实现（单任务非阻塞轮询；时限硬收口）
 *
 * 毫秒源=esp_timer（.c 文件不走 Arduino millis）；FreeRTOS vTaskDelay 让位。
 */
#include "dlna_http.h"
#include "../DlnaLogic.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "lwip/sockets.h"
#include <fcntl.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define DLNA_REQ_IDLE_MS 2000  /* 请求空闲窗（2.23.137 放宽：手机 WiFi 慢启动/分段发 2KB body，1s 太紧） */
#define DLNA_CONN_MAX_MS 3000  /* 单连接总寿命（2.23.137：800ms 会掐还在收体的真机请求） */
#define DLNA_SEND_DRAIN_MS 300 /* 响应发送 drain deadline（互审 P1-8） */

static DlnaHttpHandler s_handler = NULL;

void dlnaHttpSetHandler(DlnaHttpHandler fn) { s_handler = fn; }

static uint32_t nowMs(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000LL);
}

bool dlnaHttpOpen(DlnaHttp *h, const char **errStage)
{
    *errStage = NULL;
    if (!h)
        return false;
    h->listenFd = -1;
    h->connFd = -1;
    h->rxLen = 0;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
    {
        *errStage = "http-socket";
        return false;
    }
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(DLNA_HTTP_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
        listen(fd, 4) < 0)
    {
        close(fd);
        *errStage = "http-bind";
        return false;
    }
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0)
        fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    h->listenFd = fd;
    return true;
}

static void connReset(DlnaHttp *h)
{
    if (h->connFd >= 0)
    {
        /* §7.15 刀3：RST 关闭（SO_LINGER 0）——服务器主动 close 会留 TIME_WAIT
         * PCB（lwip MEMP_NUM_TCP_PCB 池仅数个，约 60s 回收）；SOAP 短连接连环
         * 测试 5~6 个即耗尽 PCB 池=新连接被 RST（PC 侧 WinError 10054 实锤，
         * runner_113621 形态）。「时好时坏/复位即好」均由此。UPnP 响应已发完，
         * RST 收尾控制点可容忍（嵌入式服务器标准做法） */
        struct linger lg = { .l_onoff = 1, .l_linger = 0 };
        setsockopt(h->connFd, SOL_SOCKET, SO_LINGER, &lg, sizeof(lg));
        close(h->connFd);
        h->connFd = -1;
    }
    h->rxLen = 0;
}

/* 非阻塞 send + drain deadline（超时丢弃剩余直接返回——慢客户端占不住任务） */
static void sendDrain(int fd, const char *data, size_t len, uint32_t startMs)
{
    size_t off = 0;
    while (off < len)
    {
        uint32_t now = nowMs();
        if (now - startMs > DLNA_SEND_DRAIN_MS)
            return;
        ssize_t n = send(fd, data + off, len - off, MSG_DONTWAIT);
        if (n > 0)
        {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
        {
            vTaskDelay(pdMS_TO_TICKS(10)); /* 让位等对端收窗（deadline 兜底） */
            continue;
        }
        return; /* 发送错误：放弃 */
    }
}

static void sendResponse(int fd, int status, const char *ctype,
                         const char *body, size_t bodyLen, uint32_t startMs)
{
    const char *txt = status == 200 ? "OK" : status == 404 ? "Not Found" : "Internal Server Error";
    char hdr[256];
    int n = snprintf(hdr, sizeof(hdr),
                     "HTTP/1.1 %d %s\r\n"
                     "Server: My4732Radio/2.23 UPnP/1.0\r\n"
                     "Connection: close\r\n"
                     "Content-Type: %s\r\n"
                     "Content-Length: %u\r\n"
                     "\r\n",
                     status, txt, ctype, (unsigned)bodyLen);
    if (n <= 0 || (size_t)n >= sizeof(hdr))
        return; /* 截断头=协议畸形，整包弃发（互审 P2-5） */
    sendDrain(fd, hdr, (size_t)n, startMs);
    if (bodyLen)
        sendDrain(fd, body, bodyLen, startMs);
}

static void sendGena(int fd, const char *sid, uint32_t startMs)
{
    char buf[256];
    int n = snprintf(buf, sizeof(buf),
                     "HTTP/1.1 200 OK\r\n"
                     "Server: My4732Radio/2.23 UPnP/1.0\r\n"
                     "SID: %s\r\n"
                     "TIMEOUT: Second-1800\r\n"
                     "Content-Length: 0\r\n"
                     "\r\n",
                     sid);
    if (n > 0)
        sendDrain(fd, buf, (size_t)n, startMs);
}

/* 请求处理完成：分派 handler 并应答（Connection: close 短连接；SOAP 低频串行无碍）。
 * req/resp 用上下文字段（malloc；2.23.136 栈溢出修复，禁栈上大结构——
 * 真机 PANIC.4037EC44 multi_heap_free assert 实锤：dispatch→handleSoap 链 ~9K > 栈 6144） */
static void dispatch(DlnaHttp *h, uint32_t startMs)
{
    DlnaHttpReq *req = &h->req;
    DlnaHttpResp *resp = &h->resp;
    memset(req, 0, sizeof(*req));
    memset(resp, 0, sizeof(*resp));
    resp->status = 200;
    resp->isXml = true;

    char method[16], path[160];
    if (sscanf(h->rxBuf, "%15s %159s", method, path) != 2)
    {
        connReset(h);
        return;
    }
    snprintf(req->path, sizeof(req->path), "%s", path);
    req->isGet = strcmp(method, "GET") == 0 || strcmp(method, "HEAD") == 0;
    req->isPost = strcmp(method, "POST") == 0;
    req->isSubscribe = strcmp(method, "SUBSCRIBE") == 0;
    req->isUnsubscribe = strcmp(method, "UNSUBSCRIBE") == 0;
    if (req->isPost)
        dlnaHeaderFind(h->rxBuf, "SOAPACTION", req->soapAction, sizeof(req->soapAction));
    if (req->isSubscribe || req->isUnsubscribe)
    {
        dlnaHeaderFind(h->rxBuf, "CALLBACK", req->callback, sizeof(req->callback));
        dlnaHeaderFind(h->rxBuf, "SID", req->sidHdr, sizeof(req->sidHdr));
    }
    const char *body = strstr(h->rxBuf, "\r\n\r\n");
    if (body && req->isPost)
        snprintf(req->body, sizeof(req->body), "%s", body + 4);

    if (s_handler)
        s_handler(req, resp);

    /* §7.10 码审 P0-1：发送预算起点改 handler 返回后——原 startMs 在 dispatch 入口
     * 取样，handler 内同步耗时（如 take(DL) 挂起 AP 栈 1~2s）被计入 DLNA_SEND_DRAIN_
     * MS=300ms 截止沿=响应整包静默丢弃（sendDrain 超时从 0 字节起拒发），控制点只
     * 见连接被关。300ms 只应约束真正的发送阶段 */
    uint32_t respStartMs = nowMs();
    if (resp->sid) /* GENA 订阅确认（方案 §2.2：SID+TIMEOUT，不 NOTIFY） */
        sendGena(h->connFd, resp->sid, respStartMs);
    else if (resp->bodyRef) /* §7.9 刀D4：静态大文档（SCPD）直发 */
        sendResponse(h->connFd, resp->status,
                     resp->isXml ? "text/xml; charset=\"utf-8\"" : "text/plain",
                     resp->bodyRef, strlen(resp->bodyRef), respStartMs);
    else
        sendResponse(h->connFd, resp->status,
                     resp->isXml ? "text/xml; charset=\"utf-8\"" : "text/plain",
                     resp->body, strlen(resp->body), respStartMs);
    connReset(h);
}

void dlnaHttpPoll(DlnaHttp *h, uint32_t tickMs)
{
    if (!h || h->listenFd < 0)
        return;

    /* 无连接：accept（非阻塞，EAGAIN 就地判读） */
    if (h->connFd < 0)
    {
        struct sockaddr_in peer;
        socklen_t plen = sizeof(peer);
        int fd = accept(h->listenFd, (struct sockaddr *)&peer, &plen);
        if (fd >= 0)
        {
            int fl = fcntl(fd, F_GETFL, 0);
            if (fl >= 0)
                fcntl(fd, F_SETFL, fl | O_NONBLOCK);
            int nd = 1;
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nd, sizeof(nd));
            h->connFd = fd;
            h->connStartMs = tickMs;
            h->rxLen = 0;
        }
        return;
    }

    /* 超时限：断（互审 P1-8；connStartMs 与 tickMs 同源防回绕误差） */
    if (tickMs - h->connStartMs > DLNA_CONN_MAX_MS ||
        (h->rxLen == 0 && tickMs - h->connStartMs > DLNA_REQ_IDLE_MS))
    {
        connReset(h);
        return;
    }

    /* 读：直到头结束（POST 再等体到 Content-Length 或 cap） */
    for (int burst = 0; burst < 4; burst++)
    {
        if (h->rxLen >= sizeof(h->rxBuf) - 1)
        {
            connReset(h); /* 超限断（§5.5） */
            return;
        }
        ssize_t n = recv(h->connFd, h->rxBuf + h->rxLen,
                         sizeof(h->rxBuf) - 1 - h->rxLen, MSG_DONTWAIT);
        if (n > 0)
        {
            h->rxLen += (size_t)n;
            h->rxBuf[h->rxLen] = 0;
        }
        else if (n == 0)
        {
            connReset(h); /* 对端关 */
            return;
        }
        else if (!(errno == EAGAIN || errno == EWOULDBLOCK))
        {
            connReset(h); /* 其他错误就地判读，不粘滞 */
            return;
        }
        /* 判完整性 */
        const char *headEnd = strstr(h->rxBuf, "\r\n\r\n");
        if (!headEnd)
            continue; /* 头未完：下拍再读（空闲窗兜底） */
        char cl[24] = "0";
        dlnaHeaderFind(h->rxBuf, "CONTENT-LENGTH", cl, sizeof(cl));
        size_t want = (size_t)(headEnd + 4 - h->rxBuf) + (size_t)strtoul(cl, NULL, 10);
        if (h->rxLen >= want || h->rxLen >= sizeof(h->rxBuf) - 1)
        {
            dispatch(h, nowMs());
            return;
        }
        if (n <= 0)
            break; /* 这拍没新数据且体未齐：等下拍 */
    }
}

bool dlnaGenaNotify(const char *ip, uint16_t port, const char *path,
                    const char *sid, uint32_t seq, const char *lastChangeEscaped)
{
    if (!ip || !path || !sid || !lastChangeEscaped)
        return false;
    char body[1280]; /* 码审 P2-1：LastChange 全量事件+长签名 URI 转义余量（1024 静默拒发） */
    int bn = snprintf(body, sizeof(body),
                      "<?xml version=\"1.0\"?>"
                      "<e:propertyset xmlns:e=\"urn:schemas-upnp-org:event-1-0\">"
                      "<e:property><LastChange>%s</LastChange></e:property>"
                      "</e:propertyset>",
                      lastChangeEscaped);
    if (bn <= 0 || (size_t)bn >= sizeof(body))
        return false;
    char hdr[512];
    int hn = snprintf(hdr, sizeof(hdr),
                      "NOTIFY %s HTTP/1.1\r\n"
                      "HOST: %s:%u\r\n"
                      "CONTENT-TYPE: text/xml; charset=\"utf-8\"\r\n"
                      "NT: upnp:event\r\n"
                      "NTS: upnp:propchange\r\n"
                      "SID: %s\r\n"
                      "SEQ: %u\r\n"
                      "Content-Length: %d\r\n"
                      "\r\n",
                      path, ip, (unsigned)port, sid, (unsigned)seq, bn);
    if (hn <= 0 || (size_t)hn >= sizeof(hdr))
        return false;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return false;
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0)
        fcntl(fd, F_SETFL, fl | O_NONBLOCK); /* lwip 纪律：connect/send 全非阻塞 */
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_aton(ip, &addr.sin_addr);
    connect(fd, (struct sockaddr *)&addr, sizeof(addr)); /* EINPROGRESS 预期 */
    uint32_t start = nowMs();
    bool sent = false;
    size_t off = 0, total = (size_t)hn + (size_t)bn;
    /* 发送窗 600ms：send 在未连上时返 ENOTCONN（就地判读重试），连上后即吞头+体 */
    while (!sent && nowMs() - start < 600)
    {
        vTaskDelay(pdMS_TO_TICKS(20));
        if (off < (size_t)hn)
        {
            ssize_t n = send(fd, hdr + off, (size_t)hn - off, MSG_DONTWAIT);
            if (n > 0)
                off += (size_t)n;
            else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != ENOTCONN &&
                     errno != EPIPE)
                break;
            continue;
        }
        ssize_t n = send(fd, body + (off - (size_t)hn), (size_t)bn - (off - (size_t)hn),
                         MSG_DONTWAIT);
        if (n > 0)
            off += (size_t)n;
        else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != ENOTCONN &&
                 errno != EPIPE)
            break;
        if (off >= total)
            sent = true;
    }
    /* §7.15 刀3 同款：外发 NOTIFY 事件连接 RST 收尾（主动 close 留 TIME_WAIT PCB
     * 60s——GENA 订阅后每次状态变更都外发，同池耗尽路径） */
    {
        struct linger lg = { .l_onoff = 1, .l_linger = 0 };
        setsockopt(fd, SOL_SOCKET, SO_LINGER, &lg, sizeof(lg));
    }
    close(fd);
    return sent;
}

void dlnaHttpClose(DlnaHttp *h)
{
    if (!h)
        return;
    if (h->connFd >= 0)
        close(h->connFd);
    if (h->listenFd >= 0)
        close(h->listenFd);
    h->connFd = -1;
    h->listenFd = -1;
    h->rxLen = 0;
}
