/**
 * @file TuneAccel.cpp
 * @brief 手动调谐拨轮加速状态机实现（纯逻辑，规则序=优先级，见方案 §33.2）
 */
#include "TuneAccel.h"

void TuneAccel::reset(void)
{
    m_conn = 0;
    m_dir = 0; /* 归零后首事件必走"新一轮"分支（m_dir==0），m_lastMs 残值无影响 */
}

int TuneAccel::multOf(int conn)
{
    if (conn >= 30) return 8;
    if (conn >= 15) return 4;
    if (conn >= 6) return 2;
    return 1;
}

int TuneAccel::feed(int dir, int n, uint32_t nowMs)
{
    if (n < 1) n = 1; /* 防御：DialEncoder steps 恒非零，脏值按一格 */
    uint32_t dt = nowMs - m_lastMs; /* 无符号减法，uint32 回绕安全（家法） */
    if (m_dir == 0 || dt > TUNE_ACCEL_RESET_MS)
        m_conn = 0;                       /* 首事件/停顿超门：新的一轮 */
    else if (dir != m_dir)
        m_conn /= 2;                      /* 反转减半：降约一档（回调不失控、往返不顿挫） */
    m_conn += n;
    /* 收尾必做（互审 P2-4）：反转分支后不更新 m_dir 会让连续反转每格都减半 */
    m_dir = (int8_t)(dir > 0 ? 1 : -1);
    m_lastMs = nowMs;
    return n * multOf(m_conn);
}
