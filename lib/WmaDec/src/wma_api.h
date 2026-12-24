/*
 * wma_api.h — WMA 解码器对外接口（lib/WmaDec）
 *
 * 用法（AudioI2S WMADecoder / native 测试共用）：
 *   Decoder d; d.start(pcmFn, metaFn, user);
 *   d.feed(原始 ASF 文件字节, 任意切块);   // header→data→packets 状态机推进
 *   d.eof(); d.stop();
 *
 * 线程模型：单线程上下文调用（与 AudioI2S 音频任务一致）；无内部锁。
 */
#ifndef WMADEC_WMA_API_H
#define WMADEC_WMA_API_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 元信息（ASF 头解析完成时经 metaFn 交付一次） */
typedef struct WmaMeta
{
    int codec_id;       /* 0x160=WMAv1 0x161=WMAv2（0x162 Pro 由上层拒收，不达此处） */
    int channels;
    int rate;
    uint32_t bitrate;   /* nAvgBytesPerSec（字节/秒） */
    int blockalign;
    uint32_t packet_size;
    uint64_t durMs;     /* play_duration/10000（毫秒） */
} WmaMeta;

/* PCM 交付：交织 int16 立体声（mono 复制到双声道），frames=每通道样本数。
 * buf 生命周期=回调返回前 */
typedef void (*WmaPcmFn)(const int16_t *interleaved, int frames, void *user);
typedef void (*WmaMetaFn)(const WmaMeta *meta, void *user);

typedef struct WmaDecoder WmaDecoder;

/* 创建解码器（context 走 PSRAM/native malloc；arena 幂等分配）。
 * 失败返回 NULL */
WmaDecoder *wma_dec_start(WmaPcmFn pcm, WmaMetaFn meta, void *user);

/* 喂原始 ASF 字节（任意切块；跨调用保留半包态） */
void wma_dec_feed(WmaDecoder *d, const uint8_t *data, size_t len);

/* 数据源结束 */
void wma_dec_eof(WmaDecoder *d);

/* 销毁（arena 保留供下次会话复用；wma_arena_free 由全局卸载路径调） */
void wma_dec_stop(WmaDecoder *d);

/* 累计已交付 PCM 帧数（进度/耗时对账） */
uint64_t wma_dec_frames(const WmaDecoder *d);

/* 诊断：ctx 数组哨兵校验（native guard 形态专用） */
void wma_api_guard_check(WmaDecoder *d);

/* 诊断：致命错误位 / ASF 头就绪位 / 已喂字节数 / 音频交付字节数 */
int wma_dec_fatal(const WmaDecoder *d);
int wma_dec_header_ready(const WmaDecoder *d);
uint64_t wma_dec_fed(const WmaDecoder *d);
uint64_t wma_dec_audio_bytes(const WmaDecoder *d);

#ifdef __cplusplus
}
#endif
#endif
