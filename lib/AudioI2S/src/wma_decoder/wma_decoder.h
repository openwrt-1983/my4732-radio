/* wma_decoder.h — WMA 解码器（AudioI2S Decoder 接口适配）
 *
 * v2-28 WebDAV（docs/WebDAV订阅播放方案.md §3.1-v）：内嵌 lib/WmaDec 内核
 * （Rockbox libwma 定点解码 + asf_stream push 容器解析），PCM 经内部环形
 * 缓冲交出（decode() 逐帧拉取，InBuff 大块喂入与 outbuf 单帧容量解耦）。
 * PCM 口径：交错 int16 立体声（mono 复制双声道），对齐 MP3Decoder 形态。
 */
#pragma once

#include "../Audio.h"
#include "../../WmaDec/src/wma_api.h"

class WMADecoder : public Decoder {

  public:
    WMADecoder(Audio& audioRef) : Decoder(audioRef), audio(audioRef) {}
    ~WMADecoder() { reset(); }
    bool                  init() override;
    void                  clear() override;
    void                  reset() override;
    bool                  isValid() override;
    int32_t               findSyncWord(uint8_t* buf, int32_t nBytes) override;
    uint8_t               getChannels() override;
    uint32_t              getSampleRate() override;
    uint8_t               getBitsPerSample() override;
    uint32_t              getBitRate() override;
    uint32_t              getAudioDataStart() override;
    uint32_t              getAudioFileDuration() override;
    const char*           getStreamTitle() override;
    const char*           whoIsIt() override;
    int32_t               decode(uint8_t* inbuf, int32_t* bytesLeft, int32_t* outbuf) override;
    void                  setRawBlockParams(uint8_t channels, uint32_t sampleRate, uint8_t BPS, uint32_t tsis, uint32_t AuDaLength) override;
    std::vector<uint32_t> getMetadataBlockPicture() override;
    const char*           arg1() override;
    const char*           arg2() override;
    int32_t               val1() override;
    int32_t               val2() override;
    uint32_t              getOutputSamples() override { return m_outSamples; }

  private:
    Audio& audio;
    WmaDecoder* m_dec = nullptr;     /* lib/WmaDec 内核（PSRAM context） */
    bool m_metaReady = false;        /* ASF 头解析完成（wfx 可用） */
    bool m_initDone = false;         /* wma_decode_init 已跑 */
    bool m_fatal = false;            /* ASF 结构致命错 */
    uint8_t m_channels = 2;
    uint32_t m_sampleRate = 44100;
    uint32_t m_bitRate = 0;          /* 字节/秒（WAVEFORMATEX nAvgBytesPerSec） */
    uint32_t m_durationSec = 0;
    uint32_t m_dataStart = 0;        /* ASF data packet 起始偏移（getAudioDataStart） */
    uint32_t m_outSamples = 0;       /* 本次 decode() 交付的帧数（对齐 MP3Decoder 的 outputSamps 口径） */

    /* PCM 环形缓冲（int16 交错立体声；mono 已在 wma_api 侧复制成双通道）。
     * 容量权衡（2026-10-30 真机断音根因）：Audio 单次喂入可达 16KB 压缩数据
     * （192kbps 立体声 ≈ 30000 帧 PCM），环必须容得下"一次喂入 + 正在播的一帧"，
     * 否则 onPcm 整段丢弃 → 声音一顿一卡。128KB PSRAM 换 32768 帧（743ms）余量。 */
    static constexpr size_t PCM_RING_SAMPLES = 65536; /* int16 元素数（=32768 立体声帧） */
    int16_t* m_ring = nullptr;       /* PSRAM */
    size_t m_rd = 0, m_wr = 0;       /* 读/写游标（元素） */
    uint32_t m_dropped = 0;          /* 环满丢弃的 int16 数（诊断/遥测） */

    static void pcmCbStatic(const int16_t* interleaved, int frames, void* user);
    void onPcm(const int16_t* interleaved, int frames);
    void onMeta(const WmaMeta* m);
};
