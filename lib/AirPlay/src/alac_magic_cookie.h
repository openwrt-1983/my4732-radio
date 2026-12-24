#pragma once

#include "audio/audio_receiver.h" /* 移植注：本库 src/ 根引用 audio/ 子目录，加前缀（上游 main/ 平铺） */

#define ALAC_MAGIC_COOKIE_SIZE 24

void build_alac_magic_cookie(uint8_t *cookie, const audio_format_t *fmt);
