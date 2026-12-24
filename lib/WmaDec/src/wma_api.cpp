/* wma_api.cpp — WMA 解码器胶水实现（详见 wma_api.h）
 *
 * 链路：feed → asf_st（header/packet 解析）→ on_audio（packet 音频聚拢块）→
 * superframe 分帧（codec_wma.c 范式：blockalign 整除对齐）→ wmadeci 逐帧
 * → fixed32 双通道 → 交织 int16 → pcm 回调。
 *
 * fixed32→int16 口径：Rockbox DSP_SET_SAMPLE_DEPTH=29（样本高位对齐 bit31，
 * 有效深度 29），转 16bit 右移 13 位 + 饱和；native golden 测试校准项。
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "wma_api.h"
#include "asf_stream.h"
#include "vendor/wmadec.h"
#include "vendor/wmafixed.h"
#include "wma_mem.h"

#ifdef WMADEC_NATIVE
#include <stdlib.h>
#include <stdio.h>
#else
#include <Arduino.h>
#include <esp_heap_caps.h>
#endif

struct WmaDecoder
{
    AsfStream asf;
    WMADecodeContext *ctx; /* PSRAM（~50KB） */
    WmaPcmFn pcm;
    WmaMetaFn meta;
    void *user;
    int metaSent;
    int blockalign;
    uint64_t frames;
    int fatal; /* ASF 结构致命错（停止推进） */
};

/* fixed32→int16 饱和转换（口径见头注释） */
static inline int16_t f32_to_i16(int32_t v)
{
    /* v3.5 校准（2026-10-30 与 ffmpeg 参考逐样本比对定标）：Rockbox fixed32 满度 ≈2^30，
     * 正确右移是 **14**（同一 WMA 文件，我方 RMS/峰值与 ffmpeg 解码比值恒为 16.0，
     * 即原 >>18 少乘 16）。早期 >>13 会削波、改 >>18 只是把"更响的错误"调成"很轻的错误"，
     * 且当时对照的 golden 取自同样错误的解码结果（噪声）——不是有效参考。 */
    int32_t s = v >> 14;
    if (s > 32767)
        s = 32767;
    else if (s < -32768)
        s = -32768;
    return (int16_t)s;
}

/* superframe 分帧+解码（codec_wma.c:183-218 范式移植） */
static void process_audio(WmaDecoder *d, const uint8_t *chunk, int len)
{
    if (!d->ctx || d->fatal || len <= 0)
        return;
    if (d->ctx->frame_len == 0)
        return; /* v3.0：wma_decode_init 未完成（meta 前首包）：丢包防未初始化解码 */
#ifdef WMADEC_SKIP_DECODE
    d->frames += len / 4; /* 二分实验：跳过 superframe 解码，仅统计 */
    return;
#endif
    int packetsize = len;
    if (d->blockalign > 0 && len % d->blockalign == 0)
        packetsize = d->blockalign;

    /* 审查缺陷4：8KB 交错缓冲不能放任务栈（音频任务仅 3500B）——arena 单例
     * （单 WmaDecoder 顺序转换，无重入；native/真机同形态） */
    static int16_t *s_convBuf = NULL;
    if (!s_convBuf)
        s_convBuf = (int16_t *)wma_arena_take(sizeof(int16_t) * 2 * BLOCK_MAX_SIZE);
    int16_t *outbuf = s_convBuf;
    if (!outbuf)
        return;
#ifndef WMADEC_NATIVE
    {
        static bool s_mapOnce = false;
        if (!s_mapOnce)
        {
            s_mapOnce = true;
            LOG_PRINTF("[wdav-map] conv=%p..%p\n", (void *)outbuf,
                          (void *)(outbuf + 2 * BLOCK_MAX_SIZE));
        }
    }
#endif
    for (int offset = 0; offset < len; offset += packetsize)
    {
        const uint8_t *packet = chunk + offset;
        int remaining = len - offset;
        int sz = packetsize < remaining ? packetsize : remaining;
        if (sz <= 0)
            break;
        wma_decode_superframe_init(d->ctx, packet, sz);
        for (int i = 0; i < d->ctx->nb_frames; i++)
        {
            int wmares = wma_decode_superframe_frame(d->ctx, packet, sz);
#ifdef WDAV_DIAG
            {
                if (!heap_caps_check_integrity_all(true))
                    LOG_PRINTF("[wdav] CORRUPT after superframe off=%d wmares=%d\n", offset, wmares);
                static int s_maxWmares = 0;
                if (wmares > s_maxWmares) { s_maxWmares = wmares; LOG_PRINTF("[wdav] maxWmares=%d\n", wmares); }
            }
#endif
            if (wmares < 0)
            {
#if defined(WDAV_AUDIO_DIAG) || defined(WDAV_DIAG)
                {
                    static int s_failN = 0;
                    if (s_failN < 5)
                    {
                        s_failN++;
                        LOG_PRINTF("[wdav] sf-fail#%d off=%d sz=%d ba=%d len=%d nb=%d blk=%d exb=%d/%d exp0=%d useExp=%d\n",
                                      s_failN, offset, sz, d->blockalign, len, d->ctx->nb_frames,
                                      d->ctx->block_len, d->ctx->exponents_bsize[0],
                                      d->ctx->exponents_bsize[1], d->ctx->max_exponent[0],
                                      (int)d->ctx->use_exp_vlc);
                    }
                    else
                    {
                        static int s_failTotal = 0;
                        if ((++s_failTotal & 0x3f) == 0)
                            LOG_PRINTF("[wdav] sf-fail total=%d\n", s_failTotal + 5);
                    }
                }
#endif
                break; /* 解码错：丢本 superframe 剩余帧（错包容忍） */
            }
            if (wmares > 0)
            {
#if defined(WDAV_AUDIO_DIAG) || defined(WMADEC_NATIVE)
                /* 每 superframe 解码参数签名（前 10 个）：定位设备/native 分歧根因 */
                {
                    static int s_sigN = 0;
                    if (s_sigN < 10)
                    {
#ifdef WMADEC_NATIVE
                        fprintf(stderr, "[sig%d] wm=%d ch=%d/%d ms=%d noise=%d blk=%d exb=%d/%d mexp=%d/%d\n",
                                s_sigN, wmares, d->ctx->channel_coded[0], d->ctx->channel_coded[1],
                                (int)d->ctx->ms_stereo, (int)d->ctx->use_noise_coding, d->ctx->block_len,
                                d->ctx->exponents_bsize[0], d->ctx->exponents_bsize[1],
                                d->ctx->max_exponent[0], d->ctx->max_exponent[1]);
#else
                        LOG_PRINTF("[sig%d] wm=%d ch=%d/%d ms=%d noise=%d blk=%d exb=%d/%d mexp=%d/%d\n",
                                      s_sigN, wmares, d->ctx->channel_coded[0], d->ctx->channel_coded[1],
                                      (int)d->ctx->ms_stereo, (int)d->ctx->use_noise_coding, d->ctx->block_len,
                                      d->ctx->exponents_bsize[0], d->ctx->exponents_bsize[1],
                                      d->ctx->max_exponent[0], d->ctx->max_exponent[1]);
#endif
                        s_sigN++;
                    }
                }
#endif
#ifdef WMADEC_NATIVE
                if (d->frames == 0)
                { /* 首帧原始 fixed32 抽样（定标校准+断链定位） */
                    FILE *g = fopen("wma_first_frame.txt", "w");
                    const fixed32(*fd)[2][BLOCK_MAX_SIZE * 2] = (const fixed32(*)[2][BLOCK_MAX_SIZE * 2])d->ctx->frame_out;
                    if (g)
                    {
                        for (int k = 0; k < 16; k++)
                            fprintf(g, "ch0[%d]=%d ch1[%d]=%d\n", k, (*fd)[0][k], k, (*fd)[1][k]);
                        fprintf(g, "exp0[0..7]: %d %d %d %d %d %d %d %d\n",
                                d->ctx->exponents[0][0], d->ctx->exponents[0][1],
                                d->ctx->exponents[0][2], d->ctx->exponents[0][3],
                                d->ctx->exponents[0][4], d->ctx->exponents[0][5],
                                d->ctx->exponents[0][6], d->ctx->exponents[0][7]);
                        fprintf(g, "maxExp0=%d chCoded0=%d frameLen=%d blockLen=%d blkNum=%d nbBlk=%d useNoise=%d useExpVlc=%d\n",
                                d->ctx->max_exponent[0], d->ctx->channel_coded[0],
                                d->ctx->frame_len, d->ctx->block_len, d->ctx->block_num,
                                d->ctx->nb_block_sizes, d->ctx->use_noise_coding,
                                d->ctx->use_exp_vlc);
                        fclose(g);
                    }
                }
#endif
                /* 非交织双通道 fixed32 → 交织 int16（mono 复制） */
                const fixed32(*fo)[2][BLOCK_MAX_SIZE * 2] = (const fixed32(*)[2][BLOCK_MAX_SIZE * 2])d->ctx->frame_out;
                int16_t *o = outbuf;
                if (d->ctx->nb_channels == 1)
                {
                    for (int n = 0; n < wmares; n++)
                    {
                        int16_t s = f32_to_i16((*fo)[0][n]);
                        *o++ = s;
                        *o++ = s;
                    }
                }
                else
                {
                    for (int n = 0; n < wmares; n++)
                    {
                        *o++ = f32_to_i16((*fo)[0][n]);
                        *o++ = f32_to_i16((*fo)[1][n]);
                    }
                }
                if (d->pcm)
                    d->pcm(outbuf, wmares, d->user);
                d->frames += (uint64_t)wmares;
            }
        }
    }
}

static void asf_audio_cb_impl(const uint8_t *chunk, int len, void *user)
{
    process_audio((WmaDecoder *)user, chunk, len);
}

static void wmaTryInit(WmaDecoder *d);
static void asf_header_cb_impl(void *user);

extern "C" WmaDecoder *wma_dec_start(WmaPcmFn pcm, WmaMetaFn meta, void *user)
{
    if (wma_arena_init() < 0)
        return NULL;
    WmaDecoder *d = new WmaDecoder();
    if (!d)
        return NULL;
    memset(d, 0, sizeof(*d));
#ifdef WMADEC_NATIVE
    d->ctx = (WMADecodeContext *)calloc(1, sizeof(WMADecodeContext));
#else
    d->ctx = (WMADecodeContext *)heap_caps_malloc(sizeof(WMADecodeContext), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (d->ctx)
    {
        memset(d->ctx, 0, sizeof(WMADecodeContext));
        LOG_PRINTF("[wdav-map] ctx=%p..%p\n", (void *)d->ctx,
                      (void *)((uint8_t *)d->ctx + sizeof(WMADecodeContext)));
    }
#endif
    if (!d->ctx)
    {
        delete d;
        return NULL;
    }
    d->pcm = pcm;
    d->meta = meta;
    d->user = user;
    if (asf_st_init(&d->asf, asf_audio_cb_impl, d) != 0)
    {
#ifdef WMADEC_NATIVE
        free(d->ctx);
#else
        heap_caps_free(d->ctx);
#endif
        delete d;
        return NULL;
    }
    asf_st_set_header_cb(&d->asf, asf_header_cb_impl); /* v3.2：header 就绪即刻 init+开闸 */
    return d;
}

/* header 就绪 → 解码器 init + meta + 开音频门（v3.2）。
 * 由 asf_stream 在 header 解析完成的同一趟 feed 内回调（on_header），保证紧随头部的
 * 第一批 packet 不被丢；wma_dec_feed 末尾的调用是兜底（老路径/异常顺序）。 */
static void wmaTryInit(WmaDecoder *d)
{
    if (d->metaSent || !asf_st_header_ready(&d->asf))
        return;
    const asf_waveformatex_t *w = &d->asf.wfx;
    if (w->codec_id != ASF_CODEC_ID_WMAV1 && w->codec_id != ASF_CODEC_ID_WMAV2)
    {
        d->fatal = 1; /* WMA Pro/Lossless/Voice：上层按「跳过不支持格式」处理 */
        return;
    }
    d->blockalign = w->blockalign;
    if (wma_decode_init(d->ctx, (asf_waveformatex_t *)w) < 0)
    {
        d->fatal = 1;
        return;
    }
    if (d->meta)
    {
        WmaMeta m;
        m.codec_id = w->codec_id;
        m.channels = w->channels;
        m.rate = w->rate;
        m.bitrate = w->bitrate;
        m.blockalign = w->blockalign;
        m.packet_size = w->packet_size;
        m.durMs = d->asf.play_dur_100ns / 10000;
        d->meta(&m, d->user);
    }
    d->metaSent = 1;
    d->asf.audio_gate = 1; /* 解码器 init+meta 就绪后才交付音频（首包防错位） */
}

static void asf_header_cb_impl(void *user)
{
#ifdef WMADEC_NATIVE
    fprintf(stderr, "[hdrcb] fired fed=%llu\n", (unsigned long long)((WmaDecoder *)user)->asf.bytes_fed);
#endif
    wmaTryInit((WmaDecoder *)user);
}

extern "C" void wma_dec_feed(WmaDecoder *d, const uint8_t *data, size_t len)
{
    if (!d || d->fatal || !data || !len)
        return;
    if (asf_st_feed(&d->asf, data, len) < 0)
    {
        d->fatal = 1;
#ifdef WMADEC_NATIVE
        { /* 诊断写文件（追加，防多用例覆盖；PIO runner 吞 stdout/stderr） */
            FILE *g = fopen("wma_fatal.txt", "a");
            if (g)
            {
                fprintf(g, "fed=%llu state=%d hdrMode=%d objhead_have=%d bodyNeed=%u bodyHave=%u depth=%d childEnd=%llu pktState=%d pktTotal=%u errCnt=%d wfx=%#x/%d/%u/%u audio=%d\n",
                        (unsigned long long)d->asf.bytes_fed, d->asf.state, d->asf.hdr_mode,
                        d->asf.hdr_objhead_have, d->asf.hdr_body_need, d->asf.hdr_body_have,
                        d->asf.hdr_depth, (unsigned long long)d->asf.hdr_child_end,
                        d->asf.pkt_state, d->asf.pkt_len_total, d->asf.err_count,
                        d->asf.wfx.codec_id, d->asf.wfx.channels, d->asf.wfx.rate,
                        d->asf.wfx.packet_size, d->asf.wfx.audiostream);
                fclose(g);
            }
        }
#endif
        return;
    }
    wmaTryInit(d); /* 兜底：正常情况下 on_header 回调已在 feed 内完成 init */
}

extern "C" void wma_dec_eof(WmaDecoder *d)
{
    if (d)
        asf_st_eos(&d->asf);
}

extern "C" void wma_dec_stop(WmaDecoder *d)
{
    if (!d)
        return;
#ifdef WMADEC_NATIVE
    free(d->ctx);
#else
    heap_caps_free(d->ctx);
#endif
    delete d;
}

extern "C" uint64_t wma_dec_frames(const WmaDecoder *d)
{
    return d ? d->frames : 0;
}

extern "C" void wma_api_guard_check(WmaDecoder *d)
{
#ifdef WMADEC_NATIVE_GUARD
    if (d && d->ctx)
        wmadec_guard_check(d->ctx);
#endif
}

extern "C" int wma_dec_fatal(const WmaDecoder *d)
{
    return d ? d->fatal : -1;
}

extern "C" int wma_dec_header_ready(const WmaDecoder *d)
{
    return d && asf_st_header_ready(&d->asf);
}

extern "C" uint64_t wma_dec_fed(const WmaDecoder *d)
{
    return d ? d->asf.bytes_fed : 0;
}

extern "C" uint64_t wma_dec_audio_bytes(const WmaDecoder *d)
{
    return d ? d->asf.audio_bytes_out : 0;
}
