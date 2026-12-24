/* wma_decoder.cpp — WMA 解码器适配实现（详见 wma_decoder.h）
 *
 * v2-28（PATCHES.md 登记）。对账要点（方案 §11.3）：
 * - decode(data, &bytesLeft, outbuf)：喂 InBuff 连续段（≤maxBlocksize 16384）给
 *   wma_dec_feed；asf_stream 将字节全量拷入内部状态（packet 半包亦拷贝），故
 *   InBuff 可整段释放 → bytesLeft=0 恒成立；PCM 经环形缓冲交给 outbuf（int32,
 *   int16<<16，交错 LRLR，对齐 MP3Decoder 出口口径）。
 * - 帧尺寸/消费字节数：WMA 帧独立于 InBuff 块边界（asf_stream 内部对齐
 *   blockalign），跨块半包由 asf_stream/wma 内部状态保留。
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "wma_decoder.h"

/* ---------------- PCM 环形缓冲 ---------------- */

void WMADecoder::onPcm(const int16_t* interleaved, int frames)
{
    if (!m_ring)
        return;
    /* 整包（整帧）写入或整包丢弃：早期实现逐元素判满会在环满时留下"半帧"，
     * 读侧按帧配对会错位（左右声道互换/杂音）。容量不足时丢整包，保持帧对齐。 */
    size_t n = (size_t)frames * 2;
    size_t used = (m_wr + PCM_RING_SAMPLES - m_rd) % PCM_RING_SAMPLES;
    if (n > PCM_RING_SAMPLES - 1 - used)
    {
        if (m_dropped == 0)
            LOG_PRINTF("[wdav] ring full, drop %u int16 (used=%u/%u)\n",
                          (unsigned)n, (unsigned)used, (unsigned)PCM_RING_SAMPLES);
        m_dropped += (uint32_t)n;
        return;
    }
    for (size_t i = 0; i < n; ++i)
    {
        m_ring[m_wr] = interleaved[i];
        m_wr = (m_wr + 1) % PCM_RING_SAMPLES;
    }
}

void WMADecoder::onMeta(const WmaMeta* m)
{
    m_channels = (uint8_t)(m->channels ? m->channels : 2);
    m_sampleRate = m->rate;
    m_bitRate = m->bitrate;         /* 字节/秒 */
    m_durationSec = (uint32_t)(m->durMs / 1000);
    m_dataStart = 0;                /* asf_stream 的 first_packet_off 经 wma_dec_frames 间接不可得：用 feed 计数，见 decode() */
    m_metaReady = true;
}

void WMADecoder::pcmCbStatic(const int16_t* interleaved, int frames, void* user)
{
    ((WMADecoder *)user)->onPcm(interleaved, frames);
}

/* ---------------- Decoder 接口 ---------------- */

bool WMADecoder::init()
{
    if (!m_ring)
    {
        m_ring = (int16_t *)heap_caps_malloc(PCM_RING_SAMPLES * sizeof(int16_t),
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (m_ring)
            memset(m_ring, 0, PCM_RING_SAMPLES * sizeof(int16_t));
    }
    LOG_PRINTF("[wdav-map] ring=%p..%p\n", (void *)m_ring,
                  (void *)(m_ring + PCM_RING_SAMPLES)); /* 诊断 */
    return m_ring != nullptr;
}

void WMADecoder::clear()
{
    reset();
}

void WMADecoder::reset()
{
    if (m_dec)
    {
        wma_dec_stop(m_dec);
        m_dec = nullptr;
    }
    if (m_ring)
    {
        heap_caps_free(m_ring);
        m_ring = nullptr;
    }
    m_metaReady = false;
    m_initDone = false;
    m_fatal = false;
    m_rd = m_wr = 0;
    m_dropped = 0;
    m_channels = 2;
    m_sampleRate = 44100;
    m_bitRate = 0;
    m_durationSec = 0;
    m_dataStart = 0;
}

bool WMADecoder::isValid()
{
    return m_ring != nullptr;
}

/* WMA 无 sync word 概念（容器态由 asf_stream 自持）：恒 0=立即就绪 */
int32_t WMADecoder::findSyncWord(uint8_t* buf, int32_t nBytes)
{
    (void)buf;
    (void)nBytes;
    return 0;
}

uint8_t WMADecoder::getChannels() { return m_channels; }
uint32_t WMADecoder::getSampleRate() { return m_sampleRate; }
uint8_t WMADecoder::getBitsPerSample() { return 16; }
uint32_t WMADecoder::getBitRate() { return m_bitRate * 8; } /* 音频口径=bit/s */

uint32_t WMADecoder::getAudioDataStart()
{
    return m_dataStart;
}

uint32_t WMADecoder::getAudioFileDuration()
{
    return m_durationSec;
}

const char* WMADecoder::getStreamTitle() { return NULL; }
const char* WMADecoder::whoIsIt() { return "WMA v1/v2 (Rockbox libwma fixed)"; }
std::vector<uint32_t> WMADecoder::getMetadataBlockPicture() { return {}; }
const char* WMADecoder::arg1() { return NULL; }
const char* WMADecoder::arg2() { return NULL; }
int32_t WMADecoder::val1() { return 0; }
int32_t WMADecoder::val2() { return 0; }

void WMADecoder::setRawBlockParams(uint8_t channels, uint32_t sampleRate, uint8_t BPS, uint32_t tsis, uint32_t AuDaLength)
{
    (void)channels;
    (void)sampleRate;
    (void)BPS;
    (void)tsis;
    (void)AuDaLength;
}

int32_t WMADecoder::decode(uint8_t* inbuf, int32_t* bytesLeft, int32_t* outbuf)
{
#ifdef WDAV_AUDIO_DIAG
    const uint32_t t_dec0 = (uint32_t)micros(); /* RTF 打点：本次 decode 耗时 */
#endif
    if (!m_ring || m_fatal)
        return -100;

    /* 懒建内核（InBuff 首块到位） */
    if (!m_dec)
    {
        m_dec = wma_dec_start(pcmCbStatic, nullptr, this);
        if (!m_dec)
            return -100;
    }

    size_t used0 = (m_wr + PCM_RING_SAMPLES - m_rd) % PCM_RING_SAMPLES;
    size_t freeFrames = (PCM_RING_SAMPLES - 1 - used0) / 2;

    /* ---- 喂入预算：环空闲帧数折算成"最多可喂多少压缩字节" ----
     * 无预算直接喂整块（真机实测首块 35900B）→ 192kbps 展开约 66000 帧，
     * 环只存得下一部分，onPcm 整段丢弃 = 声音一顿一卡（2026-10-30 根因）。
     * 每压缩字节产出帧数 ≈ rate / bitRateBytesPerSec（CBR 精确；VBR 取标称值
     * 再乘 0.8 安全系数）。头部再留 4096 帧余量：asf 会把半包攒着跨调用交付，
     * PCM 产出一拍滞后，不留余量时末帧会因环满被整包丢弃（实测 used=61440）。 */
    const size_t headroomFrames = 4096;
    size_t usableFrames = freeFrames > headroomFrames ? freeFrames - headroomFrames : 0;
    int32_t inLen = *bytesLeft;
    if (inLen > 0)
    {
        const uint32_t bps = m_bitRate ? m_bitRate : 24000; /* 字节/秒；首块 meta 未就绪按 192kbps 估 */
        const uint32_t rate = m_sampleRate ? m_sampleRate : 44100;
        size_t feedCap = (size_t)((uint64_t)usableFrames * bps * 8 / ((uint64_t)rate * 10));
        if (feedCap > 16384)
            feedCap = 16384; /* 与 InBuff maxBlocksize 同口径 */
        int32_t feed = inLen < (int32_t)feedCap ? inLen : (int32_t)feedCap;
        if (feed == 0)
            feed = 1; /* 只要还有输入就至少推进 1 字节：0 消费会让 Audio 上层走
                       * 「framesize is 0, start decoding again」→ 连续 0 消费被当解码失败停播
                       * （512 帧小片交付实测踩中）。1 字节进 asf 缓冲，不产生 PCM，安全 */
        if (feed > 0)
        {
            wma_dec_feed(m_dec, inbuf, (size_t)feed);
            *bytesLeft -= feed; /* 只上报实际消费量，InBuff 按 bytesWasRead 推进（对齐 MP3 口径） */
        }
    }

    if (wma_dec_fatal(m_dec))
    {
        m_fatal = true; /* 不支持编码/ASF 结构致命错：交上层按解码错误停播 */
        return -100;
    }

    /* meta 就绪（首块内 header 解析完成）→ 让 AudioI2S 拿到速率 */
    if (m_metaReady && !m_initDone)
        m_initDone = true; /* setDecoderItems 由 Audio 在 m_validSamples 首次非零后调 */

    /* 从环形缓冲取 PCM 到 outbuf（int32, int16<<16 交错）；单次上限 512 帧
     * = 11.6ms（2026-10-30 真机欠载实测：I2S DMA 只有 8×256 帧≈46ms，若单次交付
     * 也按 46ms（2048 帧）走，等于零余量——音频任务任何 >0ms 抖动都让 DMA 见底，
     * 实测每 5s 空档 40~130ms（13~2.7% 静音）+ 偶发 644ms 大停顿。片小则喂得勤，
     * DMA 常保 4 片余量，抖动被吸收；同时交付间隔 11.6ms << NetRadio 80ms 断流判据）。
     * 单次 512 帧 = 1024 int32，远小于 m_outBuff 9216。 */
    const size_t maxFrames = 512;
    size_t availFrames = ((m_wr + PCM_RING_SAMPLES - m_rd) % PCM_RING_SAMPLES) / 2;
    size_t frames = availFrames < maxFrames ? availFrames : maxFrames;
    size_t rd = m_rd;
    uint32_t outSamples = 0;
    for (size_t f = 0; f < frames; ++f)
    {
        outbuf[outSamples++] = (int32_t)m_ring[rd] << 16;
        rd = (rd + 1) % PCM_RING_SAMPLES;
        outbuf[outSamples++] = (int32_t)m_ring[rd] << 16;
        rd = (rd + 1) % PCM_RING_SAMPLES;
    }
#ifdef WDAV_AUDIO_DIAG
    /* 内容正确性取证：把送出的 int16 PCM 按**每 5 秒一个窗口**做 CRC32（窗口 0..7），
     * 与 native 参考解码（同源码，skip=w*220500）逐窗比对——定位第一个分歧窗口。
     * 另附逐 superframe(2048 帧) CRC 前 44 个，用于窗口内部的精确定位。 */
    {
        static uint32_t s_total = 0;
        static uint32_t s_wcrc[8] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu,
                                     0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
        static uint32_t s_wn[8] = {0};
        static uint64_t s_wabs[8] = {0};
        static uint32_t s_wmax[8] = {0};
        static bool s_wdone[8] = {false};
        static uint32_t s_gcrc = 0xFFFFFFFFu;
        static int s_track = -1;
        const uint32_t kWin = 220500; /* 5s */
        if (s_track < 0)
        {
            s_track = 0;
        }
        size_t base = m_rd;
        for (size_t f = 0; f < frames; ++f)
        {
            uint32_t idx = s_total + (uint32_t)f;
            int16_t smp[2] = {m_ring[(base + f * 2) % PCM_RING_SAMPLES],
                              m_ring[(base + f * 2 + 1) % PCM_RING_SAMPLES]};
            if (idx == 0)
                LOG_PRINTF("[pcmcrc] f0=%d,%d\n", (int)smp[0], (int)smp[1]);
            /* 逐 superframe CRC（前 44 个） */
            {
                for (int c = 0; c < 2; ++c)
                {
                    uint8_t bs[2] = {(uint8_t)(smp[c] & 0xff), (uint8_t)((smp[c] >> 8) & 0xff)};
                    for (int b = 0; b < 2; ++b)
                    {
                        s_gcrc ^= bs[b];
                        for (int k = 0; k < 8; ++k)
                            s_gcrc = (s_gcrc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(s_gcrc & 1)));
                    }
                }
                if (((idx + 1) % 2048) == 0)
                {
                    uint32_t g = idx / 2048;
                    if (g < 44)
                        LOG_PRINTF("[pcmcrc] g%u=%08X\n", (unsigned)g, (unsigned)(s_gcrc ^ 0xFFFFFFFFu));
                    s_gcrc = 0xFFFFFFFFu;
                }
            }
            uint32_t w = idx / kWin;
            if (w < 8 && !s_wdone[w])
            {
                for (int c = 0; c < 2; ++c)
                {
                    uint8_t bs[2] = {(uint8_t)(smp[c] & 0xff), (uint8_t)((smp[c] >> 8) & 0xff)};
                    for (int b = 0; b < 2; ++b)
                    {
                        s_wcrc[w] ^= bs[b];
                        for (int k = 0; k < 8; ++k)
                            s_wcrc[w] = (s_wcrc[w] >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(s_wcrc[w] & 1)));
                    }
                }
                for (int c = 0; c < 2; ++c)
                {
                    int32_t v = smp[c];
                    uint32_t a = (uint32_t)(v < 0 ? -v : v);
                    s_wabs[w] += a;
                    if (a > s_wmax[w])
                        s_wmax[w] = a;
                }
                if (++s_wn[w] >= kWin)
                {
                    s_wdone[w] = true;
                    LOG_PRINTF("[pcmcrc] W%u n=%u crc=%08X abs=%llu max=%u\n", (unsigned)w, (unsigned)s_wn[w],
                                  (unsigned)(s_wcrc[w] ^ 0xFFFFFFFFu),
                                  (unsigned long long)s_wabs[w], (unsigned)s_wmax[w]);
                }
            }
        }
        s_total += (uint32_t)frames;
    }
#endif
    m_rd = rd;
    m_outSamples = (uint32_t)frames; /* 帧数（Audio 侧 m_validSamples 同口径） */

    /* 输速率遥测（WDAV_AUDIO_DIAG 诊断口径：每 5s 交付帧数应 ≈ rate*5；远低于=断供） */
#ifdef WDAV_AUDIO_DIAG
    {
        static uint32_t s_t0 = 0;
        static uint32_t s_frames = 0;
        static uint32_t s_decUs = 0; /* 窗口内 decode 累计耗时（RTF 分子） */
        s_frames += (uint32_t)frames;
        s_decUs += (uint32_t)micros() - t_dec0;
        uint32_t now = (uint32_t)millis();
        if (s_t0 == 0)
            s_t0 = now;
        if (now - s_t0 >= 5000)
        {
            size_t usedN = (m_wr + PCM_RING_SAMPLES - m_rd) % PCM_RING_SAMPLES;
            uint32_t winUs = (now - s_t0) * 1000;
            LOG_PRINTF("[wdav] pcm %uframes/%ums (expect %u) drops=%u ringFill=%u%% rtf=%u%%\n",
                          (unsigned)s_frames, (unsigned)(now - s_t0),
                          (unsigned)(m_sampleRate * (now - s_t0) / 1000), (unsigned)m_dropped,
                          (unsigned)(usedN * 100 / PCM_RING_SAMPLES),
                          (unsigned)(winUs ? (uint64_t)s_decUs * 100 / winUs : 0));
            s_t0 = now;
            s_frames = 0;
            s_decUs = 0;
        }
    }
#endif
    return 0; /* OK（错误态经 -100/弃帧路径，位流异常由内核防御丢弃） */
}
