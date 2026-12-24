/*
 * asf_stream.h — ASF 容器 push 版流式解析（lib/WmaDec 移植件）
 *
 * v3.0 新写（docs/WebDAV订阅播放方案.md §2.3 移植面）：Rockbox libasf 的 asf.c
 * 是 pull 模型（ci->read_filebuf/request_buffer 依赖连续缓冲），与 AudioI2S 的
 * push 喂流（InBuff 任意切块）不兼容——不复用其 I/O 层；packet 层解析逻辑照
 * asf_read_packet 语义移植为状态机。许可证：GPLv2（Rockbox 同源移植）。
 *
 * 用法：asf_st_feed() 喂原始文件字节（任意切块）；解析出音频 payload 时经
 * 回调逐 packet 交付（聚拢后）；wfx/时长经查询接口取。
 */
#ifndef WMADEC_ASF_STREAM_H
#define WMADEC_ASF_STREAM_H

#include <stdint.h>
#include <stddef.h>
#include "rb_compat.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 音频 payload 交付回调：chunk 为本 packet 内聚拢的音频字节（回调返回前有效） */
typedef void (*asf_audio_cb)(const uint8_t *chunk, int len, void *user);

/* header 就绪回调（v3.2）：在 header 解析完成的**同一趟 feed 内**、后续 packet
 * 解析之前触发。用于让上层立刻 wma_decode_init + 开音频交付门——否则同一趟 feed
 * 里紧随头部的头几个 packet 会因门未开被整包丢弃，丢几个取决于喂入块大小
 * （2026-10-30 实测：native 4096B 丢 1 包、设备 16KB 丢 ~5 包 → 每集开头 ~0.5s 无声，
 * 且两侧 PCM 无法逐样本对齐）。 */
typedef void (*asf_header_cb)(void *user);

typedef struct AsfStream
{
    /* 配置 */
    asf_audio_cb on_audio;
    asf_header_cb on_header;
    void *user;

    /* 状态机 */
    int state;               /* 0=header 1=data_hdr 2=packets 3=eof */
    uint8_t hdr_buf[64];     /* data 对象头累积（46B） */
    int hdr_have;
    uint32_t hdr_total;      /* header object 总长（30B 前缀解析出） */
    uint32_t hdr_off;        /* header 已收字节 */
    /* header 子对象流式遍历（v2：hdr_buf 64B 装不下整头，改为逐对象收） */
    int hdr_mode;            /* 0=收对象头 24B 1=收 body */
    uint8_t hdr_objhead[24];
    int hdr_objhead_have;
    uint8_t hdr_body[192];   /* File Prop 104 / Stream Prop ~140 / HDR-Ext 前 22B 装得下 */
    uint32_t hdr_body_have, hdr_body_need; /* need=0 → body 字节直接丢弃 */
    int hdr_depth;           /* 0=顶层序列 1=Header Extension data 内 */
    uint64_t hdr_child_end;  /* 当前层对象序列结束的 fed 绝对偏移 */
    uint8_t *packet_buf;     /* 当前 packet 收整包缓冲（arena） */
    uint32_t packet_buf_cap;
    uint32_t packet_have;
    uint8_t *audio_acc;      /* packet 内音频聚拢缓冲（arena） */
    uint32_t audio_acc_cap;
    uint32_t audio_acc_len;
    uint8_t pkt_prefix[32];  /* packet 前缀（0x82 起的头部）累积 */
    uint32_t pkt_prefix_have;
    int pkt_state;           /* packet 内部子态：0=前缀 1=整包收集 */
    uint32_t pkt_len_total;  /* 本 packet 总长（解析出） */
    int err_count;           /* 连续错包计数（>5 致命） */

    /* 解析结果 */
    asf_waveformatex_t wfx;
    uint64_t play_dur_100ns; /* File Properties play_duration */
    uint64_t data_packets;   /* Data Object total packets */
    uint32_t first_packet_off; /* 首个 data packet 在流中的字节偏移（getAudioDataStart 对账） */
    uint64_t bytes_fed;      /* 累计喂入字节数 */
    uint64_t audio_bytes_out; /* 累计交付音频字节 */
    int audio_learn;         /* v3.0：音频流号自学习（-1=未锁定；首个非空 payload 的 sid） */
    int audio_gate;          /* v3.0：音频交付门（解码器 init/meta 完成前丢包，防首包无 blockalign 错位解码） */
} AsfStream;

/* 初始化（回调必填）；返回 0 成功 / -1 分配失败（arena） */
int asf_st_init(AsfStream *as, asf_audio_cb cb, void *user);

/* 注册 header 就绪回调（可选；必须在首次 feed 前调用） */
void asf_st_set_header_cb(AsfStream *as, asf_header_cb cb);

/* 喂原始字节（任意切块）；内部状态机推进，音频经回调交付。
 * 返回 0 正常 / <0 致命错误（ASF 结构坏） */
int asf_st_feed(AsfStream *as, const uint8_t *data, size_t len);

/* 流结束（数据源 EOF）：有未完成 packet 则静默丢弃 */
void asf_st_eos(AsfStream *as);

/* 头部是否解析完成（wfx 可用） */
int asf_st_header_ready(const AsfStream *as);

#ifdef __cplusplus
}
#endif
#endif
