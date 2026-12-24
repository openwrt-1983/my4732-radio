/**
 * @file EspAcSmoke.cpp
 * @brief esp_audio_codec AAC 解码器 S1 冒烟（docs/AAC解码器升级方案.md）
 *
 * 门禁判据：
 *  1. 链接成功（本文件引用 esp_aac_dec_* 符号，链接进 .a 即证明 ABI 通）；
 *  2. esp_aac_dec_open(aac_plus_enable=true) 返回 ESP_AUDIO_ERR_OK（AAC+ 句柄建立）；
 *  3. 堆差实测（open 前后 INTERNAL/SPIRAM 剩余与最大连续块）——工作集脚印数据；
 *  4. close 后堆回收（无泄漏迹象）。
 * 仅串口钩子 'Z' 触发（main.cpp），不进入播放链路。
 */
#if USE_ESP_AAC_DEC

#include "LogGate.h" /* 2.26.13 global log gate */

#include <Arduino.h>
extern "C" {
#include "decoder/impl/esp_aac_dec.h" /* vendor 头（-I lib/EspAudioCodec/src） */
}

static void heapSnap(const char *tag)
{
    LOG_PRINTF("[espac] %s int=%uK(maxb=%uK) psram=%uK(maxb=%uK)\n", tag,
                  (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                  (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
                  (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
                  (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
}

void espAcSmoke(void)
{
    LOG_PRINTLN("[espac] S1 smoke: esp_audio_codec AAC+ decoder");

    heapSnap("before");

    /* AAC-Plus 支持必须显式传 cfg（头文件注释：decode AAC-Plus 或无 ADTS 头时 cfg 不可为 NULL） */
    esp_aac_dec_cfg_t cfg = ESP_AAC_DEC_CONFIG_DEFAULT();
    cfg.aac_plus_enable = true; /* 完整音质的关键开关 */

    void *h = NULL;
    esp_audio_err_t err = esp_aac_dec_open(&cfg, sizeof(cfg), &h);
    LOG_PRINTF("[espac] esp_aac_dec_open -> %d handle=%p\n", (int)err, h);

    heapSnap("opened ");

    if (err == ESP_AUDIO_ERR_OK && h)
    {
        esp_aac_dec_reset(h); /* 走一次 reset 验证直连 API 完整性（不 close/open） */
        LOG_PRINTLN("[espac] esp_aac_dec_reset ok");
        esp_aac_dec_close(h);
        LOG_PRINTLN("[espac] esp_aac_dec_close ok");
    }
    else
    {
        LOG_PRINTF("[espac] FAIL: open err=%d（MEM_LACK=%d）——S1 门禁不过，检查堆/ABI\n",
                      (int)err, (int)ESP_AUDIO_ERR_MEM_LACK);
    }

    heapSnap("closed ");

    /* 版本自证（头存在则打） */
#ifdef ESP_AUDIO_CODEC_VERSION
    LOG_PRINTLN("[espac] ver=" ESP_AUDIO_CODEC_VERSION);
#endif
    LOG_PRINTLN("[espac] S1 smoke done");
}

#endif /* USE_ESP_AAC_DEC */
