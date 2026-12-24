/**
 * @file dac_compat.c
 * @brief dac.h 桩实现（协议层音量记录；本机音量桥接在会话仲裁，方案 §6.5 D6）
 */
#include "ap_dac.h"

static float s_protoVolDb = -20.0f;

void dac_set_volume(float volume_db) { s_protoVolDb = volume_db; }
float ap_compat_get_volume_db(void) { return s_protoVolDb; }
bool dac_has_sub(void) { return false; }
int dac_get_sub_offset_db(float *offset_db)
{
    if (offset_db) *offset_db = 0.0f;
    return -1; /* 上游非 esp_err 惯例：负=不支持 */
}
int dac_set_sub_offset_db(float offset_db)
{
    (void)offset_db;
    return -1;
}
