/*
 *  aac_decoder_esp.cpp
 *  esp_audio_codec AAC/HE-AAC 适配层实现（docs/AAC解码器升级方案.md 接口映射表逐项）
 *  关键映射（互审 P1）：
 *   ① getOutputSamples() 返回跨声道总样本（esp decoded_size 字节 ÷2 后即为总 int16 样本）；
 *   ② 单声道 L/R 复制填充（faad 版同构）；
 *   ③ ADTS 帧内 ID3 头检测转译 AAC_ID3_HDR=100；
 *   ④ setRawBlockParams（M4A/裸帧）= 重建 handle（no_adts_header=true + 显式 rate/ch）；
 *   ⑤ reset = esp_aac_dec_reset（禁 close/open，防 48KB 反复分配在碎片堆 MEM_LACK）；
 *   ⑥ decode 内 int16→int32<<16 原位反向扩展（免 8KB 临时缓冲）；
 *   ⑦ 解码耗时插桩（500 帧一行，level-3 门控休眠，复用 v2-18 取证口径）。
 */

#include "aac_decoder_esp.h"

#if USE_ESP_AAC_DEC

#include "esp_timer.h"
#include <esp_heap_caps.h>
#include <string.h>

/* AAC_LOG_* 复用 Audio 库日志链（与 libfaad aac_defines.h 同构，evt_log→NetRadio 打印） */
#ifndef AAC_LOG_INFO
#define AAC_LOG_INFO(fmt, ...)  Audio::AUDIO_LOG_IMPL(3, __FILE__, __LINE__, __func__, fmt, ##__VA_ARGS__)
#define AAC_LOG_WARN(fmt, ...)  Audio::AUDIO_LOG_IMPL(2, __FILE__, __LINE__, __func__, fmt, ##__VA_ARGS__)
#define AAC_LOG_ERROR(fmt, ...) Audio::AUDIO_LOG_IMPL(1, __FILE__, __LINE__, __func__, fmt, ##__VA_ARGS__)
#endif

#define AAC_ESP_TAG "[espac-dec] "

AACDecoderEsp::AACDecoderEsp(Audio& audioRef) : Decoder(audioRef), audio(audioRef) {}

// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
bool AACDecoderEsp::init() {
    m_out16.alloc_array(4608 * 2, "m_out16_esp");
    bool ok = openDecoder(false, 0, 0);
    if (ok && m_out16.valid()) m_f_decoderIsInit = true;
    AAC_LOG_INFO(AAC_ESP_TAG "init: open={} raw={}", (int)ok, (int)m_f_rawMode);
    return m_f_decoderIsInit;
}

bool AACDecoderEsp::openDecoder(bool rawMode, uint32_t sampleRate, uint8_t channels) {
    closeDecoder();
    esp_aac_dec_cfg_t cfg = ESP_AAC_DEC_CONFIG_DEFAULT();
    cfg.aac_plus_enable = true;         /* AAC+/HE-AAC 完整音质（本方案核心目标） */
    cfg.no_adts_header = rawMode;       /* M4A/裸帧模式 */
    if (rawMode) {
        cfg.sample_rate = sampleRate;
        cfg.channel = channels;
    }
    void* h = nullptr;
    esp_audio_err_t err = esp_aac_dec_open(&cfg, sizeof(cfg), &h);
    if (err != ESP_AUDIO_ERR_OK) {
        AAC_LOG_ERROR(AAC_ESP_TAG "open fail err={} raw={}", (int)err, (int)rawMode);
        return false;
    }
    m_decHandle = h;
    m_f_rawMode = rawMode;
    return true;
}

void AACDecoderEsp::closeDecoder() {
    if (m_decHandle) {
        esp_aac_dec_close(m_decHandle);
        m_decHandle = nullptr;
    }
}

void AACDecoderEsp::clear() {
    closeDecoder();
    m_f_decoderIsInit = false;
    m_validSamples = 0;
    m_aacSamplerate = 0;
    m_aacChannels = 0;
    m_frameCount = 0;
    /* 2.25.0 ADTS 重封状态清理 */
    if (m_adtsAcc) { heap_caps_free(m_adtsAcc); m_adtsAcc = nullptr; }
    m_adtsMode = false;
    m_accLen = 0;
    m_frameIdx = 0;
    m_sizes = nullptr;
    m_frameN = 0;
    m_fixedSize = 0;
}

void AACDecoderEsp::reset() {
    /* 切台/声道变化：reset 而非 close/open（防 48KB 反复分配） */
    if (m_decHandle) esp_aac_dec_reset(m_decHandle);
    m_validSamples = 0;
    m_frameCount = 0;
    m_f_sbrActive = false;
    m_f_psActive = false;
}

bool AACDecoderEsp::isValid() { return m_f_decoderIsInit && m_decHandle; }

// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
int32_t AACDecoderEsp::findSyncWord(uint8_t* buf, int32_t nBytes) {
    /* ADTS 同步字搜索（与 faad 版同构：12-bit 0xFFF + 头合法性校验） */
    const int MIN_ADTS_HEADER_SIZE = 7;
    if (!buf || nBytes < MIN_ADTS_HEADER_SIZE) return -1;
    for (int i = 0; i <= nBytes - MIN_ADTS_HEADER_SIZE; i++) {
        if (buf[i] == 0xFF && (buf[i + 1] & 0xF0) == 0xF0) {
            if ((buf[i + 1] & 0x06) != 0x00) continue;               /* Layer 必须 00 */
            uint8_t sfIdx = (buf[i + 2] & 0x3C) >> 2;
            if (sfIdx > 12) continue;                                  /* 频率索引合法 */
            int frameLen = ((buf[i + 3] & 0x03) << 11) | (buf[i + 4] << 3) | ((buf[i + 5] & 0xE0) >> 5);
            if (frameLen < MIN_ADTS_HEADER_SIZE) continue;
            return i;
        }
    }
    return -1;
}

// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
int32_t AACDecoderEsp::decode(uint8_t* inbuf, int32_t* bytesLeft, int32_t* outbuf) {
    if (!isValid() || !inbuf || !bytesLeft || !outbuf || *bytesLeft <= 0)
        return AAC_ERR;

    /* 2.25.0 M4A→ADTS 逐帧重封（HE-AACv2）：组帧+ADTS 头+ADTS 路径解码 */
    if (m_adtsMode) return decodeAdts(inbuf, bytesLeft, outbuf);

    /* ID3 头检测（ADTS 流内嵌 ID3v2，faad 版同构：返回 100 由调用侧按 ID3 长度跳段） */
    if (inbuf[0] == 'I' && inbuf[1] == 'D' && inbuf[2] == '3' && inbuf[3] != 0xFF) {
        return AAC_ID3_HDR;
    }

    /* 解码耗时取证（复用 v2-18 口径） */
    int64_t t0 = esp_timer_get_time();

    esp_audio_dec_in_raw_t raw = {
        .buffer = inbuf,
        .len = (uint32_t)*bytesLeft,
        .consumed = 0,
        .frame_recover = (esp_audio_dec_recovery_t)0,
    };
    esp_audio_dec_out_frame_t frame = {
        .buffer = (uint8_t*)m_out16.get(),
        .len = 4608 * 2 * sizeof(int16_t),
        .needed_size = 0,
        .decoded_size = 0,
    };
    esp_audio_dec_info_t info = {};
    esp_audio_err_t err = esp_aac_dec_decode(m_decHandle, &raw, &frame, &info);

    int64_t dt = esp_timer_get_time() - t0;
    m_timingSumUs += (uint32_t)dt;
    if (dt > m_timingMaxUs) m_timingMaxUs = (uint32_t)dt;
    if (++m_timingCnt >= 500) {
        AAC_LOG_INFO(AAC_ESP_TAG "decode: avg={}us max={}us frame#{}",
                     (unsigned)(m_timingSumUs / m_timingCnt), (unsigned)m_timingMaxUs, (unsigned)m_frameCount);
        m_timingCnt = 0; m_timingSumUs = 0; m_timingMaxUs = 0;
    }

    if (err != ESP_AUDIO_ERR_OK) {
        /* ERR_CONTINUE=1 可能是数据不足——与 ERR_DATA_LACK 同样静默返回等下批 */
        if (err == ESP_AUDIO_ERR_CONTINUE || err == ESP_AUDIO_ERR_DATA_LACK) {
            *bytesLeft -= (int32_t)raw.consumed; /* consumed 可能为 0：下批重试 */
            if (*bytesLeft < 0) *bytesLeft = 0;
            return AAC_NONE;
        }
        AAC_LOG_WARN(AAC_ESP_TAG "decode err={} consumed={}", (int)err, (unsigned)raw.consumed);
        *bytesLeft -= (int32_t)raw.consumed;
        if (*bytesLeft < 0) *bytesLeft = 0;
        return AAC_ERR;
    }

    /* 采样率/声道上报（首帧后即有；M4A raw 模式沿用 cfg 值） */
    if (info.sample_rate) m_aacSamplerate = info.sample_rate;
    if (info.channel) m_aacChannels = info.channel;

    /* decoded_size 字节 int16 交错 → 跨声道总样本（调用侧 ÷channels 得帧样本） */
    uint32_t totalSamples = frame.decoded_size / sizeof(int16_t);
    m_validSamples = (uint16_t)totalSamples;
    m_frameCount++;

    /* ⑥ int16→int32<<16 原位反向扩展（尾部向前，免重叠破坏）+ mono L/R 复制 */
    if (m_aacChannels == 1) {
        for (uint32_t i = totalSamples; i > 0; i--) {
            int32_t v = (int32_t)m_out16[i - 1] << 16;
            outbuf[(i - 1) * 2] = v;
            outbuf[(i - 1) * 2 + 1] = v;
        }
        m_validSamples = (uint16_t)(totalSamples * 2); /* mono 复制后总样本 ×2 */
    } else {
        for (uint32_t i = totalSamples; i > 0; i--) {
            outbuf[i - 1] = (int32_t)m_out16[i - 1] << 16;
        }
    }

    *bytesLeft -= (int32_t)raw.consumed;
    if (*bytesLeft < 0) *bytesLeft = 0;
    return AAC_NONE;
}

// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
void AACDecoderEsp::setRawBlockParams(uint8_t channels, uint32_t sampleRate, uint8_t BPS, uint32_t tsis, uint32_t AuDaLength) {
    /* M4A/裸帧：ADTS↔raw 模式切换=重建 handle（不可混用，互审 P1⑥） */
    (void)BPS; (void)tsis; (void)AuDaLength;
    if (!m_f_rawMode || m_aacSamplerate != sampleRate || m_aacChannels != channels) {
        openDecoder(true, sampleRate, channels);
        m_aacSamplerate = sampleRate;
        m_aacChannels = channels;
    }
}

uint8_t AACDecoderEsp::getChannels() { return m_aacChannels; }
uint32_t AACDecoderEsp::getSampleRate() { return m_aacSamplerate; }
uint32_t AACDecoderEsp::getOutputSamples() { return m_validSamples; }
uint8_t AACDecoderEsp::getBitsPerSample() { return 16; }
uint32_t AACDecoderEsp::getBitRate() { return 0; /* 码率由 Audio 层 ICY/EMA 管辖 */ }
uint32_t AACDecoderEsp::getAudioDataStart() { return 0; }
uint32_t AACDecoderEsp::getAudioFileDuration() { return 0; }
const char* AACDecoderEsp::getStreamTitle() { return ""; }
const char* AACDecoderEsp::whoIsIt() { return "AAC-ESP"; }
std::vector<uint32_t> AACDecoderEsp::getMetadataBlockPicture() { return {}; }
const char* AACDecoderEsp::arg1() { return m_f_sbrActive ? "SBR active" : "SBR off"; }
const char* AACDecoderEsp::arg2() { return m_f_psActive ? "PS active" : "PS off"; }
int32_t AACDecoderEsp::val1() { return m_f_psActive ? 1 : 0; }
int32_t AACDecoderEsp::val2() { return m_f_sbrActive ? 1 : 0; }


// —————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
/* 2.25.0 M4A→ADTS 帧级重封（HE-AACv2 正解）
 *
 * 背景：喜马拉雅 -aacv2-48K 是 HE-AACv2（ASC 核心 22050/单声道，SBR/PS 隐式）。
 * esp_aac_dec 的 raw（no_adts_header）模式对这类流不出 PCM（真机实证）；而 ADTS
 * 路径（AAC+ 电台）可正常解 HE-AAC。故由 Audio 层捕获 stsz 采样表交本类，decode()
 * 按 stsz 逐帧组「7B ADTS 头 + 裸帧」喂 ADTS 路径——容器内裸帧即转标准 ADTS 流。
 * 约束：m_outBuff=4608×2 int32，每次 decode 只解一帧后即返回。 */
void AACDecoderEsp::setAdtsParams(const uint32_t* sizes, uint32_t count, uint32_t fixedSize,
                                  uint8_t aot, uint8_t sfiIdx, uint8_t chCfg) {
    if (!m_adtsAcc) {
        m_adtsAcc = (uint8_t*)heap_caps_malloc(8200, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!m_adtsAcc) { AAC_LOG_ERROR(AAC_ESP_TAG "adts acc alloc fail"); return; }
    }
    if (m_f_rawMode) {
        openDecoder(false, 0, 0); /* raw→ADTS：重建句柄（互审 P1⑥ 同款纪律） */
    }
    m_adtsMode = m_f_decoderIsInit;
    m_f_rawMode = false;
    m_sizes = sizes;
    m_frameN = count;
    m_fixedSize = fixedSize;
    m_adtsAot = aot ? aot : 2;
    m_adtsSfi = sfiIdx;
    m_adtsCh = chCfg ? chCfg : 2;
    m_accLen = 0;
    m_frameIdx = 0;
    m_aacSamplerate = 0;
    m_aacChannels = 0;
    AAC_LOG_INFO(AAC_ESP_TAG "adts remux on: frames={} fixed={} aot={} sfi={} ch={}",
                 count, fixedSize, m_adtsAot, m_adtsSfi, m_adtsCh);
}

/* 组 7B ADTS 头（MPEG-4 / 无 CRC / fullness=0x7FF） */
static inline void adtsWriteHeader(uint8_t* h, uint8_t profile, uint8_t sfi, uint8_t ch, uint32_t len) {
    h[0] = 0xFF;
    h[1] = 0xF1;
    h[2] = (uint8_t)(((profile & 3) << 6) | ((sfi & 0xF) << 2) | ((ch >> 2) & 1));
    h[3] = (uint8_t)(((ch & 3) << 6) | ((len >> 11) & 3));
    h[4] = (uint8_t)((len >> 3) & 0xFF);
    h[5] = (uint8_t)(((len & 7) << 5) | 0x1F);
    h[6] = 0xFC;
}

int32_t AACDecoderEsp::decodeAdts(uint8_t* inbuf, int32_t* bytesLeft, int32_t* outbuf) {
    if (!isValid() || !m_adtsAcc || !inbuf || !bytesLeft || !outbuf || *bytesLeft <= 0)
        return AAC_ERR;

    int32_t left = *bytesLeft;
    uint8_t* in = inbuf;
    int32_t consumedTotal = 0;

    while (left > 0) {
        /* 表耗尽：mdat 尾部对齐剩余，直接吞掉（EOF 由 Audio 层按 dataStart+size 判定） */
        if (m_frameIdx >= m_frameN && !(m_fixedSize)) {
            consumedTotal += left;
            left = 0;
            break;
        }
        uint32_t fsize = m_fixedSize ? m_fixedSize : (m_sizes ? m_sizes[m_frameIdx] : 0);
        if (fsize < 2 || fsize > 8000) {
            /* 坏表项（表来自本文件 stsz，理论不发生）：整段放弃，交上层终态 */
            AAC_LOG_ERROR(AAC_ESP_TAG "bad frame size {} @idx={}", fsize, m_frameIdx);
            *bytesLeft -= consumedTotal;
            return AAC_ERR;
        }
        uint32_t need = fsize - m_accLen;
        if ((uint32_t)left < need) {
            /* 半帧：攒入 acc，本批到此为止（InBuff 下批续） */
            memcpy(m_adtsAcc + 7 + m_accLen, in, (size_t)left);
            m_accLen += (uint32_t)left;
            consumedTotal += left;
            left = 0;
            break;
        }
        memcpy(m_adtsAcc + 7 + m_accLen, in, need);
        in += need;
        left -= (int32_t)need;
        consumedTotal += (int32_t)need;
        m_accLen += need;

        /* 整帧到手：ADTS 头 + ADTS 路径解码 */
        uint32_t flen = 7 + m_accLen;
        adtsWriteHeader(m_adtsAcc, (uint8_t)(m_adtsAot - 1), m_adtsSfi, m_adtsCh, flen);
        esp_audio_dec_in_raw_t raw = {m_adtsAcc, (uint32_t)flen, 0, (esp_audio_dec_recovery_t)0};
        esp_audio_dec_out_frame_t frame = {(uint8_t*)m_out16.get(), (uint32_t)(4608 * 2 * sizeof(int16_t)), 0, 0};
        esp_audio_dec_info_t info = {};
        int64_t t0 = esp_timer_get_time();
        esp_audio_err_t err = esp_aac_dec_decode(m_decHandle, &raw, &frame, &info);
        int64_t dt = esp_timer_get_time() - t0;
        m_timingSumUs += (uint32_t)dt;
        if (dt > m_timingMaxUs) m_timingMaxUs = (uint32_t)dt;
        if (++m_timingCnt >= 500) {
            AAC_LOG_INFO(AAC_ESP_TAG "adts decode: avg={}us max={}us frame#{}",
                         (unsigned)(m_timingSumUs / m_timingCnt), (unsigned)m_timingMaxUs, (unsigned)m_frameCount);
            m_timingCnt = 0; m_timingSumUs = 0; m_timingMaxUs = 0;
        }

        m_accLen = 0;
        m_frameIdx++;
        if (info.sample_rate) m_aacSamplerate = info.sample_rate;
        if (info.channel) m_aacChannels = info.channel;

        if (err == ESP_AUDIO_ERR_OK && frame.decoded_size) {
            uint32_t totalSamples = frame.decoded_size / sizeof(int16_t);
            if (m_aacChannels == 1) {
                /* mono → L/R 复制（与 raw 路径同构） */
                for (uint32_t i = totalSamples; i > 0; i--) {
                    int32_t v = (int32_t)m_out16[i - 1] << 16;
                    outbuf[(i - 1) * 2] = v;
                    outbuf[(i - 1) * 2 + 1] = v;
                }
                m_validSamples = (uint16_t)(totalSamples * 2);
            } else {
                for (uint32_t i = totalSamples; i > 0; i--)
                    outbuf[i - 1] = (int32_t)m_out16[i - 1] << 16;
                m_validSamples = (uint16_t)totalSamples;
            }
            m_frameCount++;
            break; /* 每次 decode 解一帧（m_outBuff=4608×2 容量约束），余量下批续 */
        }
        /* CONTINUE/DATA_LACK：跳过该帧续走（表内帧长可信）；其余错误同样跳帧 */
    }

    *bytesLeft -= consumedTotal;
    if (*bytesLeft < 0) *bytesLeft = 0;
    return AAC_NONE;
}

#endif /* USE_ESP_AAC_DEC */
