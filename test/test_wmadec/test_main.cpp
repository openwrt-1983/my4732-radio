/* test_wmadec — WMA 解码器 native 验收（docs/WebDAV订阅播放方案.md M1）
 *
 * 样本：真实三体 WMA（H:\迅雷下载\《三体》全集1\003三体-【2007年】台球.wma，
 * 实测 WMAv2/44100/立体声/192kbps CBR/blockalign=1114）。文件名含中文与全角
 * 字符，经环境变量 WMA_TEST_SAMPLE 覆盖；默认路径用宽字符 API 打开（MinGW
 * fopen 不吃 UTF-8 路径）。样本不存在时跳过完整解码断言（CI/他人机器降级）。
 *
 * 断言面：meta（codec_id/ch/rate/blockalign）+ PCM 帧数 + RMS 有声区间 +
 * RTF 基准打印（native 参考值，真机门另测）。
 */
#include <unity.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "crash_diag.h"

extern "C" {
#include "wma_api.h"
}

#define SAMPLE_BLOCK 4096

/* H:/迅雷下载/《三体》全集1/003三体-【2007年】台球.wma（UTF-8 每字节独立分段：
 * 防 hex 转义吞后续 ASCII 字符，如 \x90+"2007" 被解析成 7 位出界） */
static const char *SAMPLE_U8 =
    "H:/"
    "\xe8\xbf\x85" "\xe9\x9b\xb7" "\xe4\xb8\x8b" "\xe8\xbd\xbd" "/"
    "\xe3\x80\x8a" "\xe4\xb8\x89" "\xe4\xbd\x93" "\xe3\x80\x8b"
    "\xe5\x85\xa8" "\xe9\x9b\x86" "1/003"
    "\xe4\xb8\x89" "\xe4\xbd\x93" "-" "\xe3\x80\x90" "2007"
    "\xe5\xb9\xb4" "\xe3\x80\x91" "\xe5\x8f\xb0" "\xe7\x90\x83" ".wma";

static FILE *open_sample(void)
{
    const char *env = getenv("WMA_TEST_SAMPLE");
    if (env)
        return fopen(env, "rb");
    /* MinGW fopen 不吃 UTF-8：转宽字符 */
    wchar_t wpath[MAX_PATH * 2];
    int n = MultiByteToWideChar(CP_UTF8, 0, SAMPLE_U8, -1, wpath, MAX_PATH * 2);
    if (n <= 0)
        return NULL;
    return _wfopen(wpath, L"rb");
}

/* ---- 测试态收集 ---- */
struct Sink
{
    WmaMeta meta;
    int metaSeen;
    uint64_t frames;
    double sumSq;
    int16_t peak;
    int16_t minVal;
};

static void meta_cb(const WmaMeta *m, void *user)
{
    Sink *s = (Sink *)user;
    s->meta = *m;
    s->metaSeen++;
}

static void pcm_cb(const int16_t *buf, int frames, void *user)
{
    Sink *s = (Sink *)user;
    for (int i = 0; i < frames * 2; i++)
    {
        double v = (double)buf[i];
        s->sumSq += v * v;
        if (buf[i] > s->peak)
            s->peak = buf[i];
        if (buf[i] < s->minVal)
            s->minVal = buf[i];
    }
    s->frames += (uint64_t)frames;
}

void setUp(void) {}
void tearDown(void) {}

/* 完整解码链：真实样本 feed 全量 */
void test_decode_real_sample(void)
{
    FILE *f = open_sample();
    if (!f)
    {
        TEST_IGNORE_MESSAGE("sample not available (set WMA_TEST_SAMPLE)");
        return;
    }
    Sink sink;
    memset(&sink, 0, sizeof(sink));

    WmaDecoder *d = wma_dec_start(pcm_cb, meta_cb, &sink);
    TEST_ASSERT_NOT_NULL(d);

    static uint8_t buf[SAMPLE_BLOCK];
    size_t n;
    uint64_t fed = 0;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
    {
        wma_dec_feed(d, buf, n);
        fed += n;
        if (sink.frames > 65u * 44100) /* 解 65s：跨过片头静音段（ffmpeg 实测 ~60s 后有声） */
            break;
    }
    wma_dec_eof(d);
    fclose(f);

    /* GUARD CHECK：解码后校验 ctx 数组间哨兵（定位越界写数组） */
    wma_api_guard_check(d);
#ifdef WMADEC_NATIVE_GUARD
    extern void wmadec_guard_dump(const WMADecodeContext *s);
    wmadec_guard_dump(d->ctx);
#endif

    printf("[wmadec] fatal=%d hdrReady=%d fed=%llu audioOut=%llu frames=%llu metaSeen=%d\n",
           wma_dec_fatal(d), wma_dec_header_ready(d),
           (unsigned long long)wma_dec_fed(d), (unsigned long long)wma_dec_audio_bytes(d),
           (unsigned long long)sink.frames, sink.metaSeen);
    { /* 诊断写文件（PIO runner 吞 stdout） */
        FILE *g = fopen("wmadec_diag.txt", "w");
        if (g)
        {
            fprintf(g, "fatal=%d hdrReady=%d fed=%llu audioOut=%llu frames=%llu metaSeen=%d\n",
                    wma_dec_fatal(d), wma_dec_header_ready(d),
                    (unsigned long long)wma_dec_fed(d), (unsigned long long)wma_dec_audio_bytes(d),
                    (unsigned long long)sink.frames, sink.metaSeen);
            fprintf(g, "codec=%#x ch=%d rate=%u bitrate=%u blk=%d pkt=%u durMs=%llu rms=%.1f peak=%d min=%d\n",
                    sink.meta.codec_id, sink.meta.channels, sink.meta.rate, sink.meta.bitrate,
                    sink.meta.blockalign, sink.meta.packet_size, (unsigned long long)sink.meta.durMs,
                    sink.frames ? __builtin_sqrt(sink.sumSq / (sink.frames * 2)) : 0.0,
                    sink.peak, sink.minVal);
            fclose(g);
        }
    }
    printf("[wmadec] fed=%lluKB frames=%llu (%.2fs audio) rms=%.1f peak=%d min=%d\n",
           (unsigned long long)(fed / 1024), (unsigned long long)sink.frames,
           sink.frames / 44100.0, sink.frames ? __builtin_sqrt(sink.sumSq / (sink.frames * 2)) : 0.0,
           sink.peak, sink.minVal);

    TEST_ASSERT_EQUAL_INT(1, sink.metaSeen);
    TEST_ASSERT_EQUAL_HEX16(0x161, sink.meta.codec_id);
    TEST_ASSERT_EQUAL_INT(2, sink.meta.channels);
    TEST_ASSERT_EQUAL_INT(44100, sink.meta.rate);
    TEST_ASSERT_EQUAL_INT(1114, sink.meta.blockalign);
    TEST_ASSERT_TRUE(sink.meta.packet_size > 0);
    TEST_ASSERT_TRUE(sink.meta.durMs > 600000); /* 台球 717.8s */
    TEST_ASSERT_TRUE(sink.frames > 100000);     /* >2.2s PCM 出来了 */
    /* RMS 有声区间（语音书：非静音非削波；移位口径校准锚）。
     * 参照 ffmpeg golden（tools/_wma_golden.py）：中段 rms~971 peak~8030 */
    double rms = __builtin_sqrt(sink.sumSq / (sink.frames * 2));
    TEST_ASSERT_TRUE(rms > 50.0 && rms < 30000.0);
    TEST_ASSERT_TRUE(sink.peak > 500 && sink.peak <= 32767);
}

/* 解码器生命周期：stop 后可重开（arena 复用） */
void test_reopen_after_stop(void)
{
    FILE *f = open_sample();
    if (!f)
    {
        TEST_IGNORE_MESSAGE("sample not available");
        return;
    }
    Sink s1, s2;
    memset(&s1, 0, sizeof(s1));
    memset(&s2, 0, sizeof(s2));

    WmaDecoder *d = wma_dec_start(pcm_cb, meta_cb, &s1);
    TEST_ASSERT_NOT_NULL(d);
    static uint8_t buf[SAMPLE_BLOCK];
    for (int i = 0; i < 64; i++)
    { /* ~256KB */
        size_t n = fread(buf, 1, sizeof(buf), f);
        if (!n)
            break;
        wma_dec_feed(d, buf, n);
    }
    wma_dec_stop(d);
    rewind(f);

    d = wma_dec_start(pcm_cb, meta_cb, &s2);
    TEST_ASSERT_NOT_NULL(d);
    for (int i = 0; i < 64; i++)
    {
        size_t n = fread(buf, 1, sizeof(buf), f);
        if (!n)
            break;
        wma_dec_feed(d, buf, n);
    }
    wma_dec_stop(d);
    fclose(f);

    TEST_ASSERT_EQUAL_INT(1, s2.metaSeen);
    TEST_ASSERT_TRUE(s2.frames > 10000);
}

/* 非 WMA 数据拒收（致命位） */
void test_reject_garbage(void)
{
    Sink s;
    memset(&s, 0, sizeof(s));
    WmaDecoder *d = wma_dec_start(pcm_cb, meta_cb, &s);
    TEST_ASSERT_NOT_NULL(d);
    static uint8_t junk[4096];
    memset(junk, 0xAB, sizeof(junk));
    wma_dec_feed(d, junk, sizeof(junk));
    TEST_ASSERT_TRUE(s.metaSeen == 0);
    wma_dec_stop(d);
}

/* 裸解码隔离实验：绕过 ASF，直接按 packet 粒度喂 payload_raw.bin
 * （tools/_wma_extract_payload.py 抽取的 32 包音频 payload）。
 * 出非零 PCM=asf_stream 交付语义问题；仍全零=wmadeci 移植问题。 */
#include "wmadec.h" /* vendor header, extern C wrapped */
#include "wma_mem.h"

void wma_api_guard_check(WmaDecoder *d);

void test_raw_superframe_decode(void)
{
    FILE *f = fopen("payload_all.bin", "rb"); /* CWD=项目根 */
    if (!f)
        f = fopen("test/test_wmadec/payload_all.bin", "rb");
    if (!f)
    {
        TEST_IGNORE_MESSAGE("payload_all.bin not found");
        return;
    }
    static uint8_t raw[8 * 1024 * 1024];
    size_t total = fread(raw, 1, sizeof(raw), f);
    fclose(f);

    TEST_ASSERT_TRUE(wma_arena_init() >= 0); /* 幂等：前序用例可能已 init（返回 0） */

    WMADecodeContext *ctx = (WMADecodeContext *)calloc(1, sizeof(WMADecodeContext));
    TEST_ASSERT_NOT_NULL(ctx);
    asf_waveformatex_t wfx;
    memset(&wfx, 0, sizeof(wfx));
    wfx.codec_id = 0x161;
    wfx.channels = 2;
    wfx.rate = 44100;
    wfx.bitrate = 24000;
    wfx.blockalign = 1114;
    wfx.packet_size = 3200;
    wfx.datalen = 10; /* 三体实测：cbSize=10 */
    /* 真实 extradata（tools/_wma_sp_dump.py 实测 body[72..82]）：flags2=0x1 */
    static const uint8_t extradata_real[10] = {0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00};
    memcpy(wfx.data, extradata_real, 10);
    { FILE *st = fopen("wma_step.txt", "w"); fprintf(st, "init-begin total=%d\n", (int)total); fclose(st); }
    int rc = wma_decode_init(ctx, &wfx);
    { FILE *st = fopen("wma_step.txt", "a"); fprintf(st, "init rc=%d nbBlk=%d frameLen=%d\n", rc, ctx->nb_block_sizes, ctx->frame_len); fclose(st); }
    TEST_ASSERT_TRUE(rc == 0);

    static int16_t outbuf[4096];
    uint64_t frames = 0;
    double sumSq = 0;
    int wmaresSum = 0;
    FILE *g = fopen("wma_raw_diag.txt", "w");
    const int unit = 1114; /* ffmpeg 模型：block_align 为解码单元 */
    for (size_t off = 0; off + (size_t)unit <= total; off += unit)
    {
        wma_decode_superframe_init(ctx, raw + off, unit);
        if (off == 0) { FILE *st = fopen("wma_step.txt", "a"); fprintf(st, "sf0 nb_frames=%d\n", ctx->nb_frames); fclose(st); }
        for (int i = 0; i < ctx->nb_frames; i++)
        {
            if (g) { fprintf(g, "frame off=%d i=%d begin\n", (int)off, i); fflush(g); }
            int wmares = wma_decode_superframe_frame(ctx, raw + off, unit);
            if (g) { fprintf(g, "frame off=%d i=%d done wmares=%d\n", (int)off, i, wmares); fflush(g); }
            if (g && off == 0 && i == 0)
                fprintf(g, "nb_frames=%d wmares0=%d lastLen=%d bitoff=%d byteOffsetBits=%d useReservoir=%d useExpVlc=%d\n",
                        ctx->nb_frames, wmares, ctx->last_superframe_len, ctx->bit_offset,
                        ctx->byte_offset_bits, ctx->use_bit_reservoir, ctx->use_exp_vlc);
            if (wmares > 0)
            {
                wmaresSum += wmares;
                const fixed32(*fo)[2][BLOCK_MAX_SIZE * 2] = (const fixed32(*)[2][BLOCK_MAX_SIZE * 2])ctx->frame_out;
                for (int n = 0; n < wmares; n++)
                {
                    int16_t a = (int16_t)((*fo)[0][n] >> 13);
                    int16_t b = (int16_t)((*fo)[1][n] >> 13);
                    outbuf[0] = a;
                    outbuf[1] = b;
                    sumSq += (double)a * a + (double)b * b;
                    frames++;
                }
            }
        }
    }
    if (g)
        fclose(g);
    free(ctx);
    TEST_ASSERT_TRUE(frames > 0);
    double rms = __builtin_sqrt(sumSq / (frames * 2 + 1));
    printf("[raw] frames=%llu rms=%.1f\n", (unsigned long long)frames, rms);
    TEST_ASSERT_TRUE(rms > 1.0); /* 裸解应出非零内容 */
}

int main(void)
{
    wmaVehInit();
    UNITY_BEGIN();
    RUN_TEST(test_decode_real_sample);
    RUN_TEST(test_reopen_after_stop);
    RUN_TEST(test_reject_garbage);
    RUN_TEST(test_raw_superframe_decode);
    return UNITY_END();
}
