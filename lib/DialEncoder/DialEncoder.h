/**
 * @file DialEncoder.h
 * @brief 拨轮编码器手势识别状态机（纯逻辑：不依赖 Arduino/LVGL，可 native 单测）
 *
 * 识别 7 种手势：向上 / 向下 / 中键短按 / 双击 / 长按（单次触发） / 按住+向上 / 按住+向下。
 * 另发 DIAL_PRESS_DOWN / DIAL_PRESS_UP 原始按压沿（消抖后，供 UI 状态块即时刷新，与手势解耦）。
 *
 * 方向约定：DIAL_UP = 数值增加方向 = 实物顺时针（本实物 A=2/B=1 顺时针解码为负，
 * invert=true 取反，2026-09-23 实测验证）；DIAL_DOWN = 逆时针。
 *
 * 用法：调用方以 5ms 周期调用 update()。时间由外部注入（nowMs，如 millis()），
 * 便于离线测试；aActive/bActive/pressedActive 传"引脚低电平（导通）为 true"。
 * 全程轮询、无 ISR，回调在调用方上下文同步执行，回调内勿做耗时操作。
 *
 * 语义取舍（测试用例固化）：
 *  - 双击在第二击"松开时"确认；第二击若变长按/按住旋转，第一击被吞（不补 CLICK）。
 *  - 双击窗口内出现旋转：先补发 DIAL_CLICK（冲销挂起的单击）再发旋转事件，
 *    防止"短按→旋转→短按"被误判为双击。
 *  - 长按后继续按住旋转仍发 DIAL_HOLD_*（consumed 不封锁 HOLD），
 *    为将来"长按进入调谐模式→旋转调节"留路。
 *  - 所有计时用无符号减法比较（nowMs - t >= N），uint32 回绕安全。
 */
#pragma once
#include <stdint.h>

/* ---- 默认阈值（如需调参，begin() 传入自定义 DialConfig，不必改库） ---- */
static constexpr uint32_t DIAL_DEBOUNCE_MS       = 20;  /* 按压消抖 */
static constexpr uint32_t DIAL_LONG_PRESS_MS     = 600; /* 长按阈值：按住达此值即发（单次，不等松开） */
static constexpr uint32_t DIAL_DOUBLE_CLICK_MS   = 250; /* 双击窗口：第一击松开 → 第二击按下 */
static constexpr int32_t  DIAL_COUNTS_PER_DETENT = 4;   /* 一格棘轮 = 4 解码计数（15格原装；30格半周期档=2，拨轮格数方案） */

/** 手势 / 原始事件 */
enum DialEvent {
    DIAL_UP = 0,        /**< 向上旋转（顺时针，steps>=1） */
    DIAL_DOWN,          /**< 向下旋转（逆时针，steps<=-1） */
    DIAL_CLICK,         /**< 中键短按（双击窗口超时确认，或窗口内旋转时冲销补发） */
    DIAL_DOUBLE_CLICK,  /**< 中键双击（第二击松开时确认） */
    DIAL_LONG_PRESS,    /**< 中键长按（按住达阈值即发，单次触发不连发） */
    DIAL_HOLD_UP,       /**< 按住状态下向上旋转 */
    DIAL_HOLD_DOWN,     /**< 按住状态下向下旋转 */
    DIAL_PRESS_DOWN,    /**< 原始：按下沿（消抖后，总发） */
    DIAL_PRESS_UP,      /**< 原始：松开沿（消抖后总发，含长按/按住旋转后的松开） */
};

/** 事件回调：steps 仅旋转类事件有效（本周期累计棘轮格数，带符号同号）；userData 为 begin 透传 */
typedef void (*DialEventFn)(DialEvent ev, int8_t steps, void *userData);

/** 可调参数（默认值即推荐值） */
struct DialConfig {
    uint32_t debounceMs    = DIAL_DEBOUNCE_MS;
    uint32_t longPressMs   = DIAL_LONG_PRESS_MS;
    uint32_t doubleClickMs = DIAL_DOUBLE_CLICK_MS;
    /* 一格棘轮的解码计数（docs/设置菜单扩展与全局音量方案.md 附：拨轮格数）：15格原装
     * （如 SIQ-02FVS3，15脉冲/15格）每格走 1 完整正交周期=4 计数；30格半周期件（如
     * EC11B15202AA，15脉冲/30格）每格仅 2 计数。配错不丢步但步进节奏错：30格件配 4 档
     * =每 2 格才 1 步；15格件配 2 档=每格 2 步（转速翻倍）。<1 视为脏值回默认 4 */
    int32_t  countsPerDetent = DIAL_COUNTS_PER_DETENT;
};

class DialEncoder {
public:
    /** @param invert 解码方向取反（本实物接线顺时针解码为负，默认 true） */
    void begin(DialEventFn cb, void *userData = 0, bool invert = true,
               const DialConfig &cfg = DialConfig());
    /** 5ms 周期调用；begin 前调用为安全空操作。
     *  采样上下文与 LVGL 解耦后的用法：硬件级定时器（esp_timer 2ms）调 update()，
     *  事件先入 SPSC 无锁环；LVGL 侧定时器调 poll() 出环并回调（见 poll 注释） */
    void update(bool aActive, bool bActive, bool pressedActive, uint32_t nowMs);
    /** 运行期切换每格计数（设置页「拨轮格数」即时生效；不重置手势状态）。
     *  切换清解码残差：残差含义随除数变，保留会在下一格冒出幻影步（≤1 步），清零最干净 */
    void setCountsPerDetent(int32_t n);
    /** 出环并分发一条挂起事件（无挂起返回 false）。LVGL 上下文调用：
     *  渲染停顿期间事件在环里排队，格数不再丢失（真机"拨三四下没反应"根因） */
    bool poll(void);
    /** 满环丢弃累计数（诊断自证用，正常应为 0） */
    uint32_t droppedEvents(void);

private:
    enum State : uint8_t { StIdle, StPressed, StPending };
    void emit(DialEvent ev, int8_t steps);
    void onPressEdge(bool pressed, uint32_t nowMs);

    DialEventFn m_cb       = 0;
    void       *m_userData = 0;
    bool        m_invert   = true;
    DialConfig  m_cfg;
    bool        m_started  = false;

    uint8_t  m_prevAb       = 0;   /* 上次 AB 相状态（bit1=A, bit0=B），跨周期保留 */
    int32_t  m_acc          = 0;   /* 解码计数残差（4 计数=1 格棘轮），快速旋转连续累加 */
    bool     m_pressed      = false; /* 消抖后按压态 */
    uint32_t m_lastEdgeMs   = 0;   /* 上次消抖确认沿时刻（无符号减法比较，回绕安全） */
    State    m_state        = StIdle;
    uint32_t m_pressAtMs    = 0;   /* 本轮按下确认时刻（长按计时起点） */
    bool     m_consumed     = false; /* 本轮按下已被旋转/长按占用 → 不再产 CLICK/DOUBLE_CLICK */
    bool     m_secondOfPair = false; /* 本轮按下是双击对的第二击 */
    uint32_t m_releaseAtMs  = 0;   /* StPending：松开时刻（双击窗口计时起点） */
};
