/**
 * @file dlna_http.h
 * @brief SOAP/描述 HTTP 控制服务器（TCP :49152；docs/DLNA音频渲染器方案.md §5.2/§5.5）
 *
 * 单连接串行 + 硬时限（互审 P1-8）：请求空闲窗 1s、连接总寿命 800ms、
 * 响应 send drain deadline 300ms——慢客户端占不住唯一服务任务。
 * 全链路非阻塞（O_NONBLOCK + MSG_DONTWAIT，§11.1 铁律）。
 */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DLNA_HTTP_PORT 49152
#define DLNA_REQ_MAX 8192  /* 2.23.137 放宽：BubbleUPnP SetURI 带完整 DIDL 头+体可超 4K（超限断连=手机端「投播断开」） */
#define DLNA_RESP_MAX 3072

typedef struct DlnaHttpReq
{
    bool isGet;
    bool isPost;
    bool isSubscribe;    /* GENA SUBSCRIBE */
    bool isUnsubscribe;  /* GENA UNSUBSCRIBE */
    char path[128];      /* /description.xml /scpd_x.xml /ctrl/<svc> */
    char soapAction[160];/* SOAPACTION 头原文（urn:...#Action） */
    char body[2048];     /* POST 体（SOAP envelope；metadata 按 §5.5 截 2KB） */
    char callback[160];  /* GENA SUBSCRIBE 的 CALLBACK 头（<http://ip:port/path>） */
    char sidHdr[48];     /* GENA SID 头（有值=续订/退订） */
} DlnaHttpReq;

typedef struct DlnaHttpResp
{
    int status;          /* 200 / 404 / 500 */
    bool isXml;          /* Content-Type: text/xml（否则 text/plain） */
    const char *sid;     /* SUBSCRIBE 成功时给 SID 串（NULL=无） */
    const char *bodyRef; /* §7.9 刀D4：静态大文档直引（全参数 SCPD 放 flash，零拷贝；
                          * 非 NULL 时 body 让位——resp->body 3072 装不下 6K+ 的 SCPD） */
    char body[DLNA_RESP_MAX];
} DlnaHttpResp;

/* 请求处理回调（门面注入；返回后 http 层负责 200/500 包装与发送） */
typedef void (*DlnaHttpHandler)(DlnaHttpReq *req, DlnaHttpResp *resp);

typedef struct DlnaHttp
{
    uint64_t magicHead; /* 堆 canary（2.23.138） */
    int listenFd;  /* -1=未开 */
    int connFd;    /* 当前连接（-1=无） */
    uint32_t connStartMs;
    char rxBuf[DLNA_REQ_MAX];
    size_t rxLen;
    /* 2.23.136 栈溢出修复：req/resp（~5.4KB）曾放任务栈——SOAP 大报文
     * dispatch→handleSoap 链 ~9K 需求 > 栈 6144=越界踩堆（真机 PANIC.4037EC44
     * multi_heap_free assert 实锤）。本结构体本身 malloc，字段随之下堆。 */
    DlnaHttpReq req;
    DlnaHttpResp resp;
    uint64_t magicTail;
} DlnaHttp;

bool dlnaHttpOpen(DlnaHttp *h, const char **errStage);
void dlnaHttpSetHandler(DlnaHttpHandler fn);
/* 每拍轮询（非阻塞）；nowMs=millis() */
void dlnaHttpPoll(DlnaHttp *h, uint32_t nowMs);
void dlnaHttpClose(DlnaHttp *h);

/* GENA 事件通知（2.23.139 D1 兑现：控制点等首条事件才推歌）。非阻塞：
 * connect EINPROGRESS + send 重试窗 600ms（lwip 纪律——禁 select/超时语义）。
 * lastChangeXml 已是转义后的 Event XML；内部包 propertyset 信封。 */
bool dlnaGenaNotify(const char *ip, uint16_t port, const char *path,
                    const char *sid, uint32_t seq, const char *lastChangeEscaped);

#ifdef __cplusplus
}
#endif
