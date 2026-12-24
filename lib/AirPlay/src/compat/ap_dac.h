/**
 * @file dac.h
 * @brief 上游 dac.h 桩（lib/AirPlay 专用，-I 顺序覆盖上游 include）
 *
 * 上游 DAC 抽象层（TAS57xx/ES8311 等 I2C DAC 音量）在本机不存在——本机音量走
 * VolumeMap+PCM5102 模拟域。桩仅记录协议层下发的音量（RTSP SET_PARAMETER volume），
 * 由后续会话仲裁桥接到本机音量链（docs/AirPlay接收方案.md §6.3/§6.5 D6）。
 */
#pragma once
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 协议层音量（dB，上游口径 -30..0）：记录+由 AirPlay 门面轮询桥接 */
void dac_set_volume(float volume_db);
float ap_compat_get_volume_db(void); /* 门面桥接读口 */

/* 本机无低音炮：恒 false/NOT_SUPPORTED */
bool dac_has_sub(void);
int dac_get_sub_offset_db(float *offset_db);
int dac_set_sub_offset_db(float offset_db);

#ifdef __cplusplus
}
#endif
