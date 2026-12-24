/**
 * @file DialEncoder.cpp
 * @brief 拨轮编码器手势识别状态机实现（见 DialEncoder.h 顶部说明）
 */
#include "DialEncoder.h"

/* 正交解码表：索引 = (上次AB << 2) | 本次AB，值 = 步进（全解码，一格棘轮计 4） */
static const int8_t ENC_TABLE[16] = {
    0, +1, -1, 0,
    -1, 0, 0, +1,
    +1, 0, 0, -1,
    0, -1, +1, 0,
};

void DialEncoder::begin(DialEventFn cb, void *userData, bool invert, const DialConfig &cfg)
{
    m_cb       = cb;
    m_userData = userData;
    m_invert   = invert;
    m_cfg      = cfg;
    if (m_cfg.countsPerDetent < 1) /* 脏值防御：除数 ≥1（0 会除零） */
        m_cfg.countsPerDetent = DIAL_COUNTS_PER_DETENT;
    m_started  = true;

    m_prevAb       = 0;
    m_acc          = 0;
    m_pressed      = false;
    m_lastEdgeMs   = 0;
    m_state        = StIdle;
    m_pressAtMs    = 0;
    m_consumed     = false;
    m_secondOfPair = false;
    m_releaseAtMs  = 0;
}

void DialEncoder::update(bool aActive, bool bActive, bool pressedActive, uint32_t nowMs)
{
    if (!m_started)
        return;

    /* ① 按压消抖（先于旋转：本 tick 刚确认按下 → 其后的旋转立即归 HOLD_*） */
    if (pressedActive != m_pressed && nowMs - m_lastEdgeMs >= m_cfg.debounceMs)
    {
        m_pressed    = pressedActive;
        m_lastEdgeMs = nowMs;
        onPressEdge(pressedActive, nowMs);
    }

    /* ② 旋转正交解码（查表；每格棘轮 = countsPerDetent 计数（15格=4/30格=2，
     * docs/设置菜单扩展与全局音量方案.md 附：拨轮格数），残差保留，快速旋转跨 tick 不丢格。
     * cpd 进段快照一次：设置页切档与 esp_timer 采样并发时，防两次读 m_cfg.countsPerDetent
     * 之间被改导致残差按新旧除数混算（快照后最坏交错影响 = 冒/吞 1 步，下次自愈） */
    const int32_t cpd = m_cfg.countsPerDetent;
    uint8_t cur = (uint8_t)((aActive << 1) | bActive);
    if (cur != m_prevAb)
    {
        int8_t d = ENC_TABLE[(m_prevAb << 2) | cur];
        m_prevAb = cur;
        if (m_invert)
            d = -d; /* 实物接线（A=2/B=1）顺时针解码为负，invert=true 实测取反 */
        if (d != 0)
        {
            m_acc += d;
            int32_t steps = m_acc / cpd;
            if (steps != 0)
            {
                m_acc -= steps * cpd;
                if (m_state == StPressed)
                {
                    /* 按住旋转：每棘轮格即发，consumed 置位（长按作废，但不封锁后续 HOLD） */
                    emit(steps > 0 ? DIAL_HOLD_UP : DIAL_HOLD_DOWN, (int8_t)steps);
                    m_consumed = true;
                }
                else
                {
                    if (m_state == StPending)
                    {
                        /* 双击窗口内旋转：冲销挂起的单击（先补发 CLICK，防误判双击） */
                        emit(DIAL_CLICK, 0);
                        m_state = StIdle;
                    }
                    emit(steps > 0 ? DIAL_UP : DIAL_DOWN, (int8_t)steps);
                }
            }
        }
    }

    /* ③ 超时检查（每 tick 必查，与本次输入是否变化无关） */
    if (m_state == StPressed && !m_consumed && nowMs - m_pressAtMs >= m_cfg.longPressMs)
    {
        emit(DIAL_LONG_PRESS, 0); /* 单次触发：consumed 置位后持住不再连发 */
        m_consumed = true;
    }
    if (m_state == StPending && nowMs - m_releaseAtMs >= m_cfg.doubleClickMs)
    {
        emit(DIAL_CLICK, 0); /* 窗口内无第二击 → 确认单击 */
        m_state = StIdle;
    }
}

void DialEncoder::setCountsPerDetent(int32_t n)
{
    if (!m_started)
        return;
    if (n < 1) /* 与 begin 同款脏值防御 */
        n = DIAL_COUNTS_PER_DETENT;
    m_cfg.countsPerDetent = n;
    m_acc = 0; /* 旧除数残差对新除数无意义，清零防幻影步（见 .h 注释） */
}

void DialEncoder::onPressEdge(bool pressed, uint32_t nowMs)
{
    if (pressed)
    {
        /* ── 按下沿 ── */
        emit(DIAL_PRESS_DOWN, 0);
        m_secondOfPair = (m_state == StPending); /* 双击对的第二击？ */
        m_state     = StPressed;
        m_pressAtMs = nowMs;
        m_consumed  = false;
        /* 注：pending 被第二击"吞并"——若第二击变长按/按住旋转，第一击不补发 CLICK */
    }
    else
    {
        /* ── 松开沿 ── */
        emit(DIAL_PRESS_UP, 0); /* consumed 与否总发（UI 状态块复位用） */
        if (m_state == StPressed && !m_consumed)
        {
            if (m_secondOfPair)
            {
                emit(DIAL_DOUBLE_CLICK, 0); /* 第二击干净松开 → 双击 */
                m_state = StIdle;
            }
            else
            {
                m_state       = StPending;
                m_releaseAtMs = nowMs;
            }
        }
        else
        {
            m_state = StIdle; /* 长按后松开 / 按住旋转后松开 → 直接回空闲 */
        }
        m_secondOfPair = false;
    }
}

/* 事件环：采样上下文（esp_timer 任务）生产，LVGL 循环 poll() 消费。
 * 单生产单消费者无锁环（64 槽，索引回绕安全）；__atomic 读写做跨核内存序。
 * 动机：原实现 update 内直接回调（回调即 LVGL 分发），采样被渲染停顿拖慢，
 * 整格 4 个正交跳变落在两次采样之间时查表位移恒 0 → 整格丢失（拨轮不跟手根因） */
static DialEvent    s_qEv[64];
static int8_t       s_qSteps[64];
static volatile uint8_t s_qHead = 0, s_qTail = 0; /* 头=生产者写，尾=消费者写 */
static uint32_t     s_qDropCnt = 0;               /* 满环丢弃计数（自证用） */

void DialEncoder::emit(DialEvent ev, int8_t steps)
{
    uint8_t head = __atomic_load_n(&s_qHead, __ATOMIC_RELAXED);
    uint8_t next = (uint8_t)((head + 1) & 63);
    if (next == s_qTail) /* 消费侧写尾，SPSC 下读它无需屏障 */
    {
        s_qDropCnt++;
        return;
    }
    s_qEv[head]    = ev;
    s_qSteps[head] = steps;
    __atomic_store_n(&s_qHead, next, __ATOMIC_RELEASE);
}

bool DialEncoder::poll(void)
{
    uint8_t head = __atomic_load_n(&s_qHead, __ATOMIC_ACQUIRE);
    if (s_qTail == head)
        return false;
    DialEvent ev   = s_qEv[s_qTail];
    int8_t   steps = s_qSteps[s_qTail];
    __atomic_store_n(&s_qTail, (uint8_t)((s_qTail + 1) & 63), __ATOMIC_RELEASE);
    if (m_cb)
        m_cb(ev, steps, m_userData);
    return true;
}

uint32_t DialEncoder::droppedEvents(void)
{
    return s_qDropCnt;
}
