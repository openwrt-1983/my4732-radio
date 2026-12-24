/*
 *  aac_decoder_esp.h
 *  esp_audio_codec（官方乐鑫）AAC/HE-AAC 解码器适配层
 *  实施依据：docs/AAC解码器升级方案.md（互审 v2 接口映射表）
 *  背景：faad 浮点/定点全速 SBR 均无法实时（41.8ms/帧 vs 42.7ms 预算，见 PATCHES v2-18/19）
 */

#pragma once

#include "../Audio.h"

#if USE_ESP_AAC_DEC

extern "C" {
#include "decoder/impl/esp_aac_dec.h" /* vendor 头（-I lib/EspAudioCodec/src，S1 冒烟同路径） */
}

class AACDecoderEsp : public Decoder {

  public:
    /* 返回码与 faad 版对齐（Audio.cpp decodeContinue 按 AACDecoder::AAC_ID3_HDR 判定，
     * 本类同名常量；Audio.cpp 引用点已改为共用枚举 AacDecRet） */
    enum : int8_t {
        AAC_ID3_HDR = 100,
        AAC_NONE = 0,
        AAC_ERR = -1,
    };

    AACDecoderEsp(Audio& audioRef);
    ~AACDecoderEsp() override { clear(); }
    bool                  init() override;
    void                  clear() override;
    void                  reset() override;
    bool                  isValid() override;
    int32_t               findSyncWord(uint8_t* buf, int32_t nBytes) override;
    uint8_t               getChannels() override;
    uint32_t              getSampleRate() override;
    uint32_t              getOutputSamples() override;
    uint8_t               getBitsPerSample() override;
    uint32_t              getBitRate() override;
    uint32_t              getAudioDataStart() override;
    uint32_t              getAudioFileDuration() override;
    const char*           getStreamTitle() override;
    const char*           whoIsIt() override;
    int32_t               decode(uint8_t* inbuf, int32_t* bytesLeft, int32_t* outbuf) override;
    void                  setRawBlockParams(uint8_t channels, uint32_t sampleRate, uint8_t BPS, uint32_t tsis, uint32_t AuDaLength) override;
    /* 2.25.0：M4A→ADTS 帧级重封。Audio 层把 stsz 采样表与本 ASC 参数交进来，
     * decode() 逐帧加 7B ADTS 头喂 esp_aac_dec 的 ADTS 路径（可解 HE-AACv2 隐式 SBR/PS）。
     * sizes=nullptr 且 fixedSize>0 = 定长帧。 */
    void                  setAdtsParams(const uint32_t* sizes, uint32_t count, uint32_t fixedSize,
                                        uint8_t aot, uint8_t sfiIdx, uint8_t chCfg) override;
    std::vector<uint32_t> getMetadataBlockPicture() override;
    const char*           arg1() override;
    const char*           arg2() override;
    int32_t               val1() override; /* Parametric Stereo */
    int32_t               val2() override; /* SBR */

  private:
    bool openDecoder(bool rawMode, uint32_t sampleRate, uint8_t channels);
    void closeDecoder();

    Audio&       audio;
    void*        m_decHandle = nullptr;   /* esp_aac_dec 句柄 */
    ps_ptr<int16_t> m_out16;              /* esp 输出 int16 交错暂存（PSRAM） */
    bool         m_f_decoderIsInit = false;
    bool         m_f_rawMode = false;     /* M4A/裸帧模式（无 ADTS 头） */
    uint32_t     m_aacSamplerate = 0;
    uint8_t      m_aacChannels = 0;
    uint16_t     m_validSamples = 0;      /* 跨声道总样本（Audio.cpp sendBytes 会 ÷channels） */
    uint32_t     m_frameCount = 0;
    bool         m_f_sbrActive = false;
    bool         m_f_psActive = false;
    /* v2-18 取证复刻：解码耗时（avg/max µs/帧 vs 42.7ms 预算） */
    uint32_t     m_timingCnt = 0, m_timingSumUs = 0, m_timingMaxUs = 0;
    /* 2.25.0 M4A→ADTS 帧级重封状态 */
    bool         m_adtsMode = false;       /* decode() 走逐帧 ADTS 重封 */
    uint8_t*     m_adtsAcc = nullptr;      /* 7B 头 + 当前裸帧 组帧缓冲（PSRAM） */
    uint32_t     m_accLen = 0;             /* acc 内已攒裸帧字节数 */
    uint32_t     m_frameIdx = 0;           /* 已消费帧序号 */
    const uint32_t* m_sizes = nullptr;     /* stsz 采样表（Audio 持有，借指针） */
    uint32_t     m_frameN = 0;             /* 表内帧数 */
    uint32_t     m_fixedSize = 0;          /* 定长帧（0=变长用表） */
    uint8_t      m_adtsAot = 2, m_adtsSfi = 7, m_adtsCh = 2;
    int32_t      decodeAdts(uint8_t* inbuf, int32_t* bytesLeft, int32_t* outbuf);
};

#endif /* USE_ESP_AAC_DEC */
