/**
 * @file led.h
 * @brief 上游 led.h 桩（lib/AirPlay 专用）：本机无上游 LED 音频律动，空实现
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline void led_audio_feed(const int16_t *pcm, size_t stereo_samples)
{
    (void)pcm;
    (void)stereo_samples;
}

#ifdef __cplusplus
}
#endif
