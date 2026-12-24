/* QTFM（蜻蜓）直播流签名直链——纯逻辑模块，无 Arduino 依赖（docs/网络收音机播放源与QTFM方案.md §3.4）
 * 算法（2026-10-02 实测验证，双重复测留痕方案附录 B）：
 *   URL = <模板>?app_id=web&ts={hex(unix秒+3600)}&sign={HMAC-MD5(签名串, 密钥)}
 *   签名串 = "app_id=web&path={百分号编码的 /live/...}&ts={同 ts}"，path 全编码（原斜杠=403）
 * 定位：防御层——CDN 当前"只验签不强制签名"（裸链 200）；无效 ts 的签名反被 403，
 * 故时间不可得时跳过签名按裸链连接（降级策略见方案 §4）。 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* URL 识别：主机「等于或后缀」.qingting.fm / .qtfm.cn（覆盖 lhttp / lhttp-hw 变体）
 * 且路径以 /live/ 开头 */
bool qtfm_is_qtfm_url(const char *url);

/* 播放前现场签名（单点调用：netradioTask doPlay 内）。非 QTFM URL 原样返回 true；
 * 已带 query 一律剥除重签（目录陈旧签名自愈）；时间不可得→剥 query 走裸链（§4 降级）；
 * 追加后超 cap → 返回 false（调用方 snapErr 不连接）。 */
bool qtfm_sign_url(char *url, size_t cap);

/* 同上但时间可注入（native golden 测试用；固件请用 qtfm_sign_url） */
bool qtfm_sign_url_at(char *url, size_t cap, int64_t nowSec);

/* 密钥应急覆盖（纯内存态；NVS 持久化由 Arduino 侧调用方负责）。NULL/空串=恢复内置默认 */
void qtfm_set_key(const char *key);

/* 时间可信判定：签名时间戳有效性前提（未对时的签名会被 CDN 403，互审 N1 实测） */
bool qtfm_time_ok(void);

#ifdef __cplusplus
}
#endif
