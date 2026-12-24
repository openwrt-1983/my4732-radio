/**
 * @file RcHttp.cpp
 * @brief RcHttp 非阻塞实现（lwip socket；详见头文件与 docs/远程控制方案.md §5.1）
 *
 * 状态机（单客户端）：NONE→(accept)→HDR→（CL>0）BODY→handler→RESP→(发完即关)→NONE。
 * 全静态缓冲：头 RC_HDR_MAX + 体 RC_BODY_MAX+1 + 线材 RC_WIRE_MAX（合计 <<16KB，坑 9 合规）。
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "RcHttp.h"
#include <Arduino.h>
#include <WiFi.h>
#include <lwip/sockets.h>
#include <fcntl.h>
#include <errno.h>
#include <string.h>

/* 线材缓冲：状态行+固定头集+响应体（CORS 头最坏 ~200B） */
#define RC_WIRE_MAX (RC_RESP_MAX + 256)

/* 单次 send() 上限（2026-11-18 波段表报障根因）：FM 播放态内部堆只剩 int=15K /
 * largest≈1332 时，**单段超过 ~1.1KB 的响应会被 WiFi/lwIP 发送链静默丢弃**——
 * 实测同一 handler：wire=1074/1127B 必达，wire=1145/1176B 必丢（设备日志 handler
 * 已 200、send 无 EAGAIN、无 stall；客户端 0 字节且 20s 无 FIN）。切成 ≤896B
 * 分段后每个 TCP 段都落在稳区（实测 1127B 以下全通），大响应（bands 整页/
 * txt/export）不再受窄窗口影响。 */
#define RC_SEND_CHUNK_MAX 896

enum RcConnState
{
    RC_CONN_NONE = 0, /* 无在途连接（可 accept） */
    RC_CONN_HDR,      /* 收请求头 */
    RC_CONN_BODY,     /* 收请求体 */
    RC_CONN_RESP      /* 发响应（部分写续传） */
};

static int s_listenFd = -1;   /* API 口 8123 */
static int s_entryFd = -1;    /* 入口口 80（浏览器裸 IP 直达；被占时容错重试） */
static bool s_entryHold = false; /* 门户会话期让位 hold（true=不重试 bind 80，rcHttpEntrySuppress 置位） */
static uint32_t s_entryRetryMs = 0; /* 入口口 bind 失败的重试节拍 */
static uint32_t s_bindIp = 0;
static int s_cliFd = -1;
static uint8_t s_state = RC_CONN_NONE;
static uint32_t s_startMs = 0;
static bool s_sleepOffDone = false; /* RC 会话内已断言 setSleep(false)（stop 时复位） */

/* 大缓冲 = 服务起时 PSRAM 按需分配、停时释放（2026-11-03 内存修复：原 BSS 常驻
 * ~11KB 即使开关关闭也从开机占内部 RAM，违背「关=零占用」，直接挤爆网收音频门） */
static char *s_hdr = NULL;
static char *s_hdrLogged = NULL; /* 已打印过的 hdr 指针（rcHttpStart 每拍轮询，bufs 打印须指针变化才发——2026-11-05 刷屏整改） */
static size_t s_hdrLen = 0;
static RcHttpReq s_req;
static char *s_body = NULL;
static size_t s_bodyLen = 0;

static char *s_wire = NULL;
static size_t s_wireLen = 0;
static size_t s_wireSent = 0;
static uint32_t s_respMs = 0; /* 进入 RESP 的时刻（发送期 stall 兜底锚） */

/* ===== 事件流槽（SSE；独立 fd 不占主槽）===== */
#define RC_EV_BUF_MAX 2048
static int s_evFd = -1;
static uint32_t s_evSig = 0;  /* 上帧 djb2 签名（变化才发） */
static char *s_evBuf = NULL;  /* 帧组装（PSRAM 按需，rcAllocBufs 一并） */

static uint32_t rcEvHash(const char *d, size_t n)
{
    uint32_t h = 5381;
    for (size_t i = 0; i < n; i++) h = h * 33u + (uint8_t)d[i];
    return h;
}

int rcHttpClientFd(void) { return s_cliFd; }
bool rcEvActive(void) { return s_evFd >= 0; }

void rcEvClose(void)
{
    if (s_evFd >= 0)
    {
        close(s_evFd);
        s_evFd = -1;
        LOG_PRINTLN("[RC] events closed");
    }
    s_evSig = 0;
}

bool rcEvAttach(int fd)
{
    if (fd < 0 || !s_evBuf) return false;
    /* 收尸后挂新（2026-11-17 回归实锤竞态）：页面「返回发现页→重进设备」间隔
     * <10ms 拍——旧连接的 FIN 尚未被 rcEvTick 消费时新连接已到，不先收尸则
     * 误判"已占用"回 503，而浏览器 EventSource 对非 200 响应规范=永久 CLOSED
     * 不自动重连 → 页面从此失去 SSE。此处先 peek 旧 fd：对端已关则立即释放槽 */
    if (s_evFd >= 0)
    {
        char tmp[16];
        int n = (int)recv(s_evFd, tmp, sizeof(tmp), MSG_DONTWAIT | MSG_PEEK);
        if (n == 0 || (n < 0 && !(errno == EWOULDBLOCK || errno == EAGAIN)))
            rcEvClose(); /* 旧连接已死：清槽继续挂新 */
        else
            return false; /* 真在用：单事件流上限（第二标签页回退轮询） */
    }
    /* SSE 响应头（无 Content-Length；浏览器按流读到 EOF；EventSource 不能带 X-RC） */
    static const char hdr[] =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/event-stream\r\n"
        "Cache-Control: no-cache\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "Connection: close\r\n\r\n";
    size_t hl = sizeof(hdr) - 1;
    int n = (int)send(fd, hdr, hl, MSG_DONTWAIT); /* 176B < pbuf 容量，一次必成 */
    if (n != (int)hl) return false;
    s_evFd = fd;
    s_evSig = 0; /* 首帧必发 */
    LOG_PRINTF("[RC] events attach fd=%d\n", fd);
    return true;
}

void rcEvPushFrame(const char *data, size_t n)
{
    if (s_evFd < 0 || !s_evBuf || !data || n == 0) return;
    uint32_t sig = rcEvHash(data, n);
    if (sig == s_evSig) return; /* 无变化 */
    size_t need = 6 + n + 2;    /* "data: " + payload + "\n\n" */
    if (need > RC_EV_BUF_MAX) return;
    memcpy(s_evBuf, "data: ", 6);
    memcpy(s_evBuf + 6, data, n);
    memcpy(s_evBuf + 6 + n, "\n\n", 2);
    int r = (int)send(s_evFd, s_evBuf, need, MSG_DONTWAIT);
    if (r != (int)need)
    {
        /* 短写/拥塞：整帧丢弃（下拍全量快照重来；SSE 允丢帧）。真错误=对端没了 */
        if (r < 0 && !(errno == EWOULDBLOCK || errno == EAGAIN))
            rcEvClose();
        return;
    }
    s_evSig = sig;
}

/* 每拍断连检测：浏览器关页/关标签→FIN；peek 非阻塞读 0=对端关 */
static void rcEvTick(void)
{
    if (s_evFd < 0) return;
    char tmp[64];
    int n = (int)recv(s_evFd, tmp, sizeof(tmp), MSG_DONTWAIT | MSG_PEEK);
    if (n == 0)
    {
        rcEvClose();
        return;
    }
    if (n < 0 && !(errno == EWOULDBLOCK || errno == EAGAIN))
        rcEvClose();
    /* n>0：客户端不该发数据，忽略（保持） */
}

static bool rcAllocBufs(void)
{
    if (s_hdr && s_body && s_wire && s_evBuf) return true;
    s_hdr = (char *)heap_caps_malloc(RC_HDR_MAX, MALLOC_CAP_SPIRAM);
    s_body = (char *)heap_caps_malloc(RC_BODY_MAX + 1, MALLOC_CAP_SPIRAM);
    s_wire = (char *)heap_caps_malloc(RC_WIRE_MAX, MALLOC_CAP_SPIRAM);
    s_evBuf = (char *)heap_caps_malloc(RC_EV_BUF_MAX, MALLOC_CAP_SPIRAM);
    if (!s_hdr || !s_body || !s_wire || !s_evBuf)
    {
        if (s_hdr) { heap_caps_free(s_hdr); s_hdr = NULL; }
        if (s_body) { heap_caps_free(s_body); s_body = NULL; }
        if (s_wire) { heap_caps_free(s_wire); s_wire = NULL; }
        if (s_evBuf) { heap_caps_free(s_evBuf); s_evBuf = NULL; }
        return false;
    }
    return true;
}

static void rcFreeBufs(void)
{
    rcEvClose(); /* 事件流随缓冲释放一并收口（fd 已用缓冲无意义） */
    if (s_hdr) { heap_caps_free(s_hdr); s_hdr = NULL; }
    s_hdrLen = 0;
    if (s_body) { heap_caps_free(s_body); s_body = NULL; }
    s_bodyLen = 0;
    if (s_wire) { heap_caps_free(s_wire); s_wire = NULL; }
    s_wireLen = 0;
    s_wireSent = 0;
    if (s_evBuf) { heap_caps_free(s_evBuf); s_evBuf = NULL; }
}

static void rcCloseClient(void)
{
    if (s_cliFd >= 0)
    {
        close(s_cliFd);
        s_cliFd = -1;
    }
    s_state = RC_CONN_NONE;
    s_hdrLen = 0;
    s_bodyLen = 0;
    s_wireLen = 0;
    s_wireSent = 0;
}

static const char *rcReason(int code)
{
    switch (code)
    {
    case 200: return "OK";
    case 202: return "Accepted";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 411: return "Length Required";
    case 413: return "Payload Too Large";
    case 417: return "Expectation Failed";
    case 429: return "Too Many Requests";
    case 431: return "Request Header Fields Too Large";
    case 503: return "Service Unavailable";
    default: return "Error";
    }
}

/* 组装线材响应（状态行+固定头集+体）；noCors=Origin 被拒场景不给许可头 */
static void rcBuildWire(const RcHttpResp *r)
{
    s_wireLen = 0;
    s_wireSent = 0;
    int n = snprintf(s_wire, RC_WIRE_MAX,
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: %s\r\n"
                     "Connection: close\r\n",
                     r->code, rcReason(r->code), r->ctype ? r->ctype : "application/json");
    if (n <= 0 || (size_t)n >= RC_WIRE_MAX)
        return;
    s_wireLen = (size_t)n;
    /* 设备入口壳页（唯一 text/html 响应）允许浏览器缓存 60s：单客户端 RC 服务在
     * 页面 1s 轮询期壳页请求要排队（真机实测 2~9s；无轮询 0.3~0.7s），缓存后
     * 重载不再打设备。60s 短窗防固件升级后壳页仍指旧 app.js 版本戳太久。 */
    if (r->ctype && strcmp(r->ctype, "text/html") == 0)
    {
        static const char cacheHdr[] = "Cache-Control: max-age=60\r\n";
        size_t cl = sizeof(cacheHdr) - 1;
        if (s_wireLen + cl < RC_WIRE_MAX)
        {
            memcpy(s_wire + s_wireLen, cacheHdr, cl);
            s_wireLen += cl;
        }
    }
    if (!r->noCors && r->code != 204)
    {
        /* 所有非 403 实际响应（含 4xx/5xx）必带 ACAO（互审二轮 P1-7 补回） */
        static const char cors[] = "Access-Control-Allow-Origin: *\r\n";
        size_t cl = sizeof(cors) - 1;
        if (s_wireLen + cl < RC_WIRE_MAX)
        {
            memcpy(s_wire + s_wireLen, cors, cl);
            s_wireLen += cl;
        }
    }
    if (r->code == 204)
    {
        static const char pre[] =
            "Access-Control-Allow-Origin: *\r\n"
            "Access-Control-Allow-Methods: GET, POST\r\n"
            "Access-Control-Allow-Headers: X-RC\r\n"
            "Access-Control-Allow-Private-Network: true\r\n"
            "Access-Control-Max-Age: 600\r\n";
        size_t pl = sizeof(pre) - 1;
        if (s_wireLen + pl < RC_WIRE_MAX)
        {
            memcpy(s_wire + s_wireLen, pre, pl);
            s_wireLen += pl;
        }
    }
    static const char cl0[] = "Content-Length: 0\r\n\r\n";
    if (r->body && r->bodyLen)
    {
        n = snprintf(s_wire + s_wireLen, RC_WIRE_MAX - s_wireLen,
                     "Content-Length: %u\r\n\r\n", (unsigned)r->bodyLen);
        if (n > 0 && s_wireLen + (size_t)n + r->bodyLen < RC_WIRE_MAX)
        {
            s_wireLen += (size_t)n;
            memcpy(s_wire + s_wireLen, r->body, r->bodyLen);
            s_wireLen += r->bodyLen;
        }
    }
    else if (s_wireLen + sizeof(cl0) - 1 < RC_WIRE_MAX)
    {
        memcpy(s_wire + s_wireLen, cl0, sizeof(cl0) - 1);
        s_wireLen += sizeof(cl0) - 1;
    }
}

static void rcRespondNow(const RcHttpResp *r)
{
    rcBuildWire(r);
    s_respMs = millis(); /* 发送期兜底锚（RC_SEND_DEADLINE_MS；见 RC_CONN_RESP 分支） */
    s_state = RC_CONN_RESP;
}

/* 非阻塞收一段：>0=字节数；0=EWOULDBLOCK 等下拍；-1=对端关/真错误 */
static int rcRecvSome(int fd, char *buf, size_t cap)
{
    int n = (int)recv(fd, buf, cap, MSG_DONTWAIT);
    if (n > 0) return n;
    if (n < 0 && (errno == EWOULDBLOCK || errno == EAGAIN)) return 0;
    return -1;
}

static void rcBindOne(int *fd, uint16_t port, uint32_t ip)
{
    if (*fd >= 0) return;
    int f = (int)socket(AF_INET, SOCK_STREAM, 0);
    if (f < 0) return;
    int en = 1;
    setsockopt(f, SOL_SOCKET, SO_REUSEADDR, &en, sizeof(en)); /* WiFi 重连重 bind */
    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = ip; /* 绑 STA IP：配网热点侧不可达（互审 P2-16） */
    if (bind(f, (sockaddr *)&addr, sizeof(addr)) != 0 || listen(f, 2) != 0)
    {
        close(f);
        return; /* 调用方按口分策：API 失败=整体失败；入口失败=容错重试 */
    }
    fcntl(f, F_SETFL, fcntl(f, F_GETFL, 0) | O_NONBLOCK); /* 坑 9a：唯一存活模式 */
    *fd = f;
    LOG_PRINTF("[RC] http listen %u.%u.%u.%u:%u\n",
                  (unsigned)(ip & 0xFF), (unsigned)((ip >> 8) & 0xFF),
                  (unsigned)((ip >> 16) & 0xFF), (unsigned)((ip >> 24) & 0xFF), port);
}

int rcHttpStart(uint32_t ipV4)
{
    if (s_listenFd >= 0 && s_bindIp != ipV4)
        rcHttpStop(); /* IP 变（重连换址）=双口重启 */
    /* RC 服务会话内保持低时延网络（2026-11-15 加载慢根修）：DTIM modem 省电把
     * RC 响应拖到秒级（全网同症，标准修法 setSleep(false)；会话内断言一次） */
    if (!s_sleepOffDone)
    {
        WiFi.setSleep(false);
        s_sleepOffDone = true;
    }
    rcBindOne(&s_listenFd, RC_HTTP_PORT, ipV4);
    if (s_listenFd < 0)
        return -1; /* API 口失败=整体失败 */
    s_bindIp = ipV4; /* 重构遗留坑：漏赋值=每拍误判 IP 变→stop/rebind 震荡（真机日志实锤） */
    if (!rcAllocBufs())
    {
        static uint32_t s_allocFailMs = 0; /* 持续失败=下拍重试再打，5s 节流（同 entry busy） */
        uint32_t now = millis();
        if (s_allocFailMs == 0 || now - s_allocFailMs >= 5000)
        {
            s_allocFailMs = now;
            LOG_PRINTLN("[RC] buf alloc FAIL (psram)");
        }
        return -3; /* 下拍 rcHttpStop/Start 重试；PSRAM 充足实际不可达 */
    }
    if (s_hdr != s_hdrLogged) /* 缓冲（重）分配才打：rcHttpStart 每拍轮询，无条件打印=串口刷屏 */
    {
        s_hdrLogged = s_hdr;
        LOG_PRINTF("[RC] bufs hdr=%p body=%p wire=%p\n", s_hdr, s_body, s_wire);
    }
    if (s_entryFd < 0 && !s_entryHold) /* 门户会话期 hold=不重试（防与门户 bind 打架，2026-11-21 v7 让位协议） */
    {
        uint32_t now = millis();
        if (s_entryRetryMs == 0 || now - s_entryRetryMs >= 5000)
        {
            s_entryRetryMs = now;
            rcBindOne(&s_entryFd, 80, ipV4); /* 被占（异常残留）=本轮跳过 5s 再试 */
            if (s_entryFd < 0)
                LOG_PRINTLN("[RC] entry :80 busy (portal?), retry 5s");
        }
    }
    return 0;
}

void rcHttpEntrySuppress(bool on)
{
    /* 门户优先（2026-11-21 用户定案①）：门户起会话前 RC 入口口 80 主动让位并 hold
     * （不 hold 则 5s 重试 bind 会与门户抢口=本批报障根因的另一半）；endSession 时
     * 解除 hold，tick 既有重试逻辑在 WiFi 回来后自动拿回 80。API 口 8123 不受影响
     * （托盘/APK/SSE 门户会话期不掉线）。 */
    if (on)
    {
        if (s_entryFd >= 0)
        {
            close(s_entryFd);
            s_entryFd = -1;
        }
        s_entryHold = true;
        LOG_PRINTLN("[RC] entry :80 yield to portal");
    }
    else
        s_entryHold = false;
}

void rcHttpStop(void)
{
    rcCloseClient(); /* desired=off 即时中止半途请求（互审二轮 P0-4 落点） */
    if (s_listenFd >= 0)
    {
        close(s_listenFd);
        s_listenFd = -1;
    }
    if (s_entryFd >= 0)
    {
        close(s_entryFd);
        s_entryFd = -1;
    }
    s_bindIp = 0;
    s_sleepOffDone = false; /* 会话结束复位：下次 RC 会话重新断言 */
    rcFreeBufs(); /* 关=真零占用：缓冲随服务释放（BSS 常驻版挤爆网收音频门的修复） */
    LOG_PRINTLN("[RC] http stop");
}

bool rcHttpRunning(void) { return s_listenFd >= 0; }
bool rcHttpEntryUp(void) { return s_entryFd >= 0; }
/* 批3 空闲自降级判定源：在途客户端连接存在=有浏览器正在使用（不空闲） */
bool rcHttpClientConnected(void) { return s_cliFd >= 0; }

void rcHttpTick(RcHttpHandlerFn handler)
{
    if (!handler || !s_hdr || !s_wire || !s_body) return; /* 缓冲未分配（stop 态）不驱动 */
    rcEvTick(); /* 事件流断连检测（独立槽，先于主槽状态机） */

    /* 请求总 deadline（互审 P1-9：慢速滴注收敛） */
    /* 请求总 deadline 只约束「读请求」阶段（NONE/HDR/BODY）——handler 同步执行
     * （commit kind=3 全量替换可达秒级）期间不存在 tick 重入，handler 返回后
     * state=RESP，若仍按总 deadline 判定会把已就绪的响应连接掐死=客户端收到
     * 「无响应关闭」而设备其实已改完（2026-11-15 commit 实锤）；RESP 阶段有
     * 独立 RC_SEND_DEADLINE_MS 兜底。 */
    if (s_cliFd >= 0 && s_state != RC_CONN_RESP &&
        millis() - s_startMs > RC_REQ_DEADLINE_MS)
    {
        rcCloseClient();
        return;
    }

    switch (s_state)
    {
    case RC_CONN_NONE:
    {
        if (s_listenFd < 0 && s_entryFd < 0) return;
        sockaddr_in from;
        socklen_t fl = sizeof(from);
        int c = -1;
        if (s_listenFd >= 0)
            c = (int)accept(s_listenFd, (sockaddr *)&from, &fl); /* API 口优先 */
        if (c < 0 && s_entryFd >= 0)
            c = (int)accept(s_entryFd, (sockaddr *)&from, &fl); /* 入口口轮询 */
        if (c < 0)
        {
            /* 2026-11-17 卡死战役：EWOULDBLOCK/EAGAIN=无来连（正常）；其它 errno
             * （EMFILE/ENOMEM 等 socket/PCB 资源耗尽）旧实现被静默吞掉，现场无日志
             * → 节流打印（同 errno 5s 一条，errno 变化立即打）。 */
            if (errno != EWOULDBLOCK && errno != EAGAIN)
            {
                static uint32_t s_accErrMs = 0;
                static int s_accErrNo = 0;
                uint32_t nowMs = millis();
                if (errno != s_accErrNo || nowMs - s_accErrMs >= 5000)
                {
                    s_accErrMs = nowMs;
                    s_accErrNo = errno;
                    LOG_PRINTF("[RC] accept FAIL errno=%d\n", errno);
                }
            }
            return;
        }
        LOG_PRINTF("[RC] accept c=%d state->HDR\n", c);
        fcntl(c, F_SETFL, fcntl(c, F_GETFL, 0) | O_NONBLOCK);
        int nd = 1;
        setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &nd, sizeof(nd)); /* 小响应不被 Nagle 拖 */
        s_cliFd = c;
        s_state = RC_CONN_HDR;
        s_startMs = millis();
        s_hdrLen = 0;
        s_bodyLen = 0;
        return;
    }
    case RC_CONN_HDR:
    {
        if (s_cliFd < 0)
        {
            s_state = RC_CONN_NONE;
            return;
        }
        char tmp[256];
        for (int round = 0; round < 8; round++) /* 单拍多收几段降轮询延迟 */
        {
            int n = rcRecvSome(s_cliFd, tmp, sizeof(tmp));
            if (n < 0)
            {
                rcCloseClient();
                return;
            }
            if (n == 0) return; /* 头未齐，等下拍 */
            for (int i = 0; i < n; i++)
                if (s_hdrLen < RC_HDR_MAX)
                    s_hdr[s_hdrLen++] = tmp[i];
            /* 终止符扫描定位（不得只看缓冲末 4 字节：LAN 上 curl 常把头+体并一个
             * 分段发来，尾随体字节会让末 4 字节判定永不命中→拖到 deadline 断连——
             * 真机 T9 批实测实锤；正确定位后把尾随体字节搬运进体缓冲） */
            size_t termStart = s_hdrLen; /* 未找到=哨兵 */
            for (size_t i = 0; i + 4 <= s_hdrLen; i++)
            {
                if (s_hdr[i] == '\r' && i + 4 <= s_hdrLen &&
                    memcmp(s_hdr + i, "\r\n\r\n", 4) == 0)
                {
                    termStart = i;
                    break;
                }
            }
            if (termStart + 4 <= s_hdrLen)
            {
                int pr = rcHttpParseRequest(s_hdr, termStart, &s_req);
                if (pr != RC_PARSE_OK)
                {
                    /* 400/411/413/431：解析层已定状态码（读体前拒）；err 细分+
                     * 带 CORS 头（非 403 实际响应必带——完成度审查 P2-6） */
                    LOG_PRINTF("[RC] parse FAIL %d\n", pr);
                    static char eb[48];
                    const char *e = "bad_request";
                    if (pr == RC_PARSE_LARGE) e = "too_large";
                    else if (pr == RC_PARSE_TE) e = "length_required";
                    else if (pr == RC_PARSE_HDRTOOLONG) e = "hdr_too_large";
                    snprintf(eb, sizeof(eb), "{\"ok\":false,\"err\":\"%s\"}", e);
                    RcHttpResp r;
                    r.code = pr;
                    r.body = eb;
                    r.bodyLen = strlen(eb);
                    r.noCors = 0;
                    rcRespondNow(&r);
                    return;
                }
                RcHttpResp r;
                memset(&r, 0, sizeof(r));
                if (s_req.expect100)
                {
                    /* Expect: 100-continue 一律 417（方案 §5.1：不支持两段式收发；
                     * 不拒则客户端等 100 不发体=拖到 deadline。完成度审查 P1-3） */
                    static const char eb[] = "{\"ok\":false,\"err\":\"expectation_failed\"}";
                    r.code = 417;
                    r.body = eb;
                    r.bodyLen = sizeof(eb) - 1;
                    r.noCors = 0;
                    rcRespondNow(&r);
                    return;
                }
                /* 尾随体字节（与头同段到达的部分）搬运进体缓冲 */
                size_t leftover = s_hdrLen - (termStart + 4);
                if (s_req.contentLen <= 0)
                    leftover = 0; /* 无体请求不收尾随字节（防 size_t 回绕假钳制溢出 s_body） */
                else if (leftover > (size_t)s_req.contentLen)
                    leftover = (size_t)s_req.contentLen; /* 单请求单连接，防超收 */
                if (leftover)
                {
                    memcpy(s_body, s_hdr + termStart + 4, leftover);
                    s_bodyLen = leftover;
                }
                if (s_req.method == RC_M_OPTIONS || s_req.contentLen <= 0 ||
                    s_bodyLen >= (size_t)s_req.contentLen)
                {
                    /* OPTIONS 预检 / 无体请求 / 体已随头齐：直接交给 handler */
                    handler(&s_req, s_body, s_req.contentLen > 0 ? s_bodyLen : 0, &r);
                    if (r.detached)
                    {
                        /* 连接已转交事件流槽：主槽释放、不组装/不发响应、不 close fd */
                        s_cliFd = -1;
                        s_state = RC_CONN_NONE;
                        s_hdrLen = 0;
                        s_bodyLen = 0;
                        LOG_PRINTF("[RC] detached %s -> events\n", s_req.path);
                        return;
                    }
                    rcRespondNow(&r);
                    LOG_PRINTF("[RC] handled %s -> %d wire=%u\n", s_req.path, r.code, (unsigned)s_wireLen);
                    return;
                }
                s_state = RC_CONN_BODY;
                return;
            }
            if (s_hdrLen >= RC_HDR_MAX)
            {
                static const char eb[] = "{\"ok\":false,\"err\":\"hdr_too_large\"}";
                RcHttpResp r;
                r.code = 431;
                r.body = eb;
                r.bodyLen = sizeof(eb) - 1;
                r.noCors = 0; /* 非 403 响应必带 ACAO（四条解析层错误口径统一，闭环复核尾巴） */
                rcRespondNow(&r);
                return;
            }
        }
        return;
    }
    case RC_CONN_BODY:
    {
        if (s_cliFd < 0)
        {
            s_state = RC_CONN_NONE;
            return;
        }
        while (s_bodyLen < (size_t)s_req.contentLen)
        {
            char tmp[256];
            int n = rcRecvSome(s_cliFd, tmp, sizeof(tmp));
            if (n < 0)
            {
                rcCloseClient();
                return;
            }
            if (n == 0) return; /* 体未齐，等下拍 */
            size_t want = (size_t)s_req.contentLen - s_bodyLen;
            size_t cp = (size_t)n < want ? (size_t)n : want;
            memcpy(s_body + s_bodyLen, tmp, cp);
            s_bodyLen += cp;
        }
        s_body[s_bodyLen] = '\0';
        RcHttpResp r;
        memset(&r, 0, sizeof(r));
        handler(&s_req, s_body, s_bodyLen, &r);
        if (r.detached)
        {
            s_cliFd = -1;
            s_state = RC_CONN_NONE;
            s_hdrLen = 0;
            s_bodyLen = 0;
            LOG_PRINTF("[RC] detached %s -> events\n", s_req.path);
            return;
        }
        rcRespondNow(&r);
        LOG_PRINTF("[RC] handled %s -> %d wire=%u\n", s_req.path, r.code, (unsigned)s_wireLen);
        return;
    }
    case RC_CONN_RESP:
    {
        while (s_wireSent < s_wireLen)
        {
            /* 部分写续传（互审二轮 §a-2：EAGAIN 不关连接，跨拍续写）；单段 ≤896B
             * 防播放态窄窗口大帧静默丢弃（见 RC_SEND_CHUNK_MAX 注释） */
            size_t chunk = s_wireLen - s_wireSent;
            if (chunk > RC_SEND_CHUNK_MAX) chunk = RC_SEND_CHUNK_MAX;
            int n = (int)send(s_cliFd, s_wire + s_wireSent, chunk, MSG_DONTWAIT);
            if (n > 0)
            {
                s_wireSent += (size_t)n;
                continue;
            }
            if (n < 0 && (errno == EWOULDBLOCK || errno == EAGAIN))
            {
                /* 发送期 stall 兜底（2026-11-14 wd/ls 真机实锤：播放态 lwip pbuf
                 * 饿死窗口 EAGAIN 永续=整请求挂死、单客户端槽被占死→全部端点
                 * 排队。请求读侧本有 RC_REQ_DEADLINE_MS，发送侧原无上限——
                 * 补 RC_SEND_DEADLINE_MS：推不动 5s=弃连接，客户端重试自愈） */
                if (s_respMs == 0 || millis() - s_respMs > RC_SEND_DEADLINE_MS)
                {
                    LOG_PRINTF("[RC] resp send stall -> close (%u/%u sent)\n",
                               (unsigned)s_wireSent, (unsigned)s_wireLen);
                    rcCloseClient();
                    return;
                }
                return;
            }
            rcCloseClient();
            return;
        }
        rcCloseClient(); /* 发完即关（Connection: close 单请求单连接） */
        return;
    }
    default:
        rcCloseClient();
        return;
    }
}
