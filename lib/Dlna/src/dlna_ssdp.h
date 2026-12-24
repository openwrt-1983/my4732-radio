/**
 * @file dlna_ssdp.h
 * @brief SSDP 发现（UDP 239.255.255.250:1900；docs/DLNA音频渲染器方案.md §5.5）
 *
 * 非阻塞纪律（项目规范 §11.1）：socket O_NONBLOCK，poll 由调用方 ~100ms 周期驱动，
 * recv EAGAIN 就地判读；应答单播回源。M-SEARCH 应答目标五元组 + alive/byebye 批。
 */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DLNA_SSDP_PORT 1900
#define DLNA_SSDP_MTU 1500

typedef struct DlnaSsdp
{
    uint64_t magicHead;       /* 堆 canary（2.23.138：合法写者永不触碰；free 前校验） */
    int sock;                 /* UDP socket（-1=未开） */
    char rx[DLNA_SSDP_MTU];   /* 收包缓冲 */
    uint64_t magicTail;
} DlnaSsdp;

/* 打开并加入多播组（SO_REUSEADDR + IP_ADD_MEMBERSHIP + TTL）；false=失败（*errStage 给阶段名） */
bool dlnaSsdpOpen(DlnaSsdp *s, const char **errStage);
/* 每拍轮询：处理 M-SEARCH 并单播应答（usnRoot=uuid:...；location=描述文档 URL） */
void dlnaSsdpPoll(DlnaSsdp *s, const char *udn, const char *location);
/* alive/byebye 批发（rootdevice/uuid/MediaRenderer/AVTransport/RenderingControl/ConnectionManager 六对） */
void dlnaSsdpNotifyAll(DlnaSsdp *s, bool alive, const char *udn, const char *location);
void dlnaSsdpClose(DlnaSsdp *s);

#ifdef __cplusplus
}
#endif
