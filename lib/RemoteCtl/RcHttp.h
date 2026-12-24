/**
 * @file RcHttp.h
 * @brief 自研极简非阻塞 HTTP/1.1 服务（docs/远程控制方案.md §5.1；替代 Arduino WebServer）
 *
 * 为什么不用 WebServer（互审 P1-8/P1-9 实证）：它在 handler 前把请求体全量读进
 * String（堆打爆面），单客户端慢速滴注可无限占用；本层在 header 阶段即拒超长体、
 * 请求总 deadline 3s、Connection: close 单请求单连接。
 *
 * 硬规则（坑 9a 纪律）：全程 fcntl(O_NONBLOCK)+MSG_DONTWAIT+调用方节拍驱动；
 * **禁 select/poll**（本构建超时可能永不触发）；部分写按「已发偏移」跨拍续写。
 * 单活动客户端（页面侧 1s 串行轮询）；backlog=2 仅缓冲握手。
 */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "RcCmdLogic.h"

#ifdef __cplusplus
extern "C" {
#endif

/* handler 填充的响应（body 指向调用方静态缓冲，本层拷进线材缓冲后发送） */
typedef struct
{
    int code;          /* HTTP 状态码；204=无体 */
    const char *body;  /* NULL=空体 */
    size_t bodyLen;
    int noCors;        /* 1=不带 CORS 头（Origin 被拒的 403；防给恶意源发许可） */
    const char *ctype; /* NULL=默认 application/json；入口页传 text/html */
    int detached;      /* 1=连接已转交事件流槽（rcEvAttach 成功）——本层不组装/不发响应 */
} RcHttpResp;

typedef void (*RcHttpHandlerFn)(const RcHttpReq *req, const char *body,
                                size_t bodyLen, RcHttpResp *resp);

/* 起监听：API 口 8123（bind 指定 STA IPv4）+ 入口口 80（浏览器地址栏裸 IP 直达，
 * 方案 §3.4 设备入口页）。幂等：已在听且 IP 未变=no-op；IP 变=重启。入口口被占
 * （配网门户会话期）容错跳过+周期重试（5s），不影响 API 口。 */
int rcHttpStart(uint32_t ipV4); /* 0=ok；非 0=socket 失败码 */
/* 停双监听+掐断在途连接（幂等；desired=off 即时中止半途请求的落点）。 */
void rcHttpStop(void);
bool rcHttpRunning(void); /* API 口在听（诊断/收敛判据口径） */
bool rcHttpEntryUp(void); /* 入口口在听（诊断） */
/* 门户优先让位（2026-11-21 v7 用户定案①）：on=立即关 80 并 hold（tick 不重试 bind，
 * 防与门户抢口）；off=解除 hold，tick 在 STA 就绪后自动拿回 80。API 口 8123 不受影响。 */
void rcHttpEntrySuppress(bool on);
/* 在途客户端连接存在（批3 空闲自降级的空闲判定依据：连接在=不空闲） */
bool rcHttpClientConnected(void);
/* 每拍驱动（非阻塞，单拍耗时 ≈ 若干收发 syscall）。handler 在本函数内同步调用
 * （调用方任务上下文），只许组装响应、禁止阻塞等待。 */
void rcHttpTick(RcHttpHandlerFn handler);

/* ===== 事件流槽（SSE，2026-11-17 提速批；docs/远程控制三屏重构方案.md §9）=====
 * EventSource 长连接用独立 fd，不占主请求槽（单槽模型下 SSE 会永久饿死写请求）。
 * 浏览器 EventSource 不能带自定义头 → /api/rc/events 豁免 X-RC（Origin 门保留）。
 * 帧=全量状态快照 `data: {...}\n\n`；djb2 签名去重，无变化不发送。 */
bool rcEvAttach(int fd);                        /* handler 内转交当前连接（先发 SSE 头）；false=已占用/失败 */
bool rcEvActive(void);                          /* 事件流在持（idle 自拆判定=有人用） */
void rcEvClose(void);                           /* 主动收口（rcHttpStop 内已调；诊断/测试用） */
void rcEvPushFrame(const char *data, size_t n); /* 变化才发（内部签名去重；短写丢帧下拍全量重来） */
int rcHttpClientFd(void);                       /* 当前请求连接 fd（仅 handler 内有效） */

#ifdef __cplusplus
}
#endif
