/**
 * @file AppUI.h
 * @brief 轻量页面路由：AppPage 描述页 + screen 切换 + 拨轮事件分发
 *
 * 页面 = AppPage{create, onEvent} 两个函数指针的常量实例（各功能模块各定义一个，
 * 如 bootPage / menuPage）。AppUI 负责：
 *   - screen 生命周期（lv_screen_load_anim auto_del，无泄漏）
 *   - 切换节流（动画未完再切则丢弃）
 *   - 按压会话 swallow（按压中切页 → 吞掉本次按压剩余事件，防误入子页）
 *   - 拨轮事件路由到当前页 onEvent
 */
#pragma once
#include <stdint.h>
#include <lvgl.h>
#include "DialEncoder.h"

/* 页面创建：在传入的空 screen 上搭建 UI（不调用 lv_screen_load） */
typedef void (*AppPageCreateFn)(lv_obj_t *screen);

/* 当前页拨轮事件处理（可为 NULL；在 lv_timer 上下文同步执行） */
typedef void (*AppPageEventFn)(DialEvent ev, int8_t steps);

/* 当前页物理按键动作处理（可为 NULL=仅全局动作；docs/物理按键与全场景绑定方案.md §8）
 * 参数为 KeyAction 值（uint8_t 防头耦合）；页内自行按状态机决定执行或忽略。
 * **返回 true=本页已处理；false=本页无此语义 → AppUI 走兜底**（PREV/NEXT→列表上/下一项，
 * 其余→无操作；用户自定义动作无实现时给一次轻提示）。
 * C 聚合初始化尾缺省=NULL/false/0：现有 {create, onEvent} 两字段页面定义零改动。 */
typedef bool (*AppPageKeyFn)(uint8_t act);

/* 页级原始键直通（2026-10-28 ETM 批新增；可为 NULL）：独立键1..3+手势在绑定矩阵
 * 解析**之前**交给页面——覆盖层态的固定键语义（如 ETM 层键2=清空/键3=重扫）不走
 * 用户绑定矩阵（新层无既有习惯，语义恒定不随改绑漂移）。key=1..3（键4=拨轮走
 * DialEvent 链不进此钩子）、gesture=KeyGesture。**返回 true=已消费（阻断矩阵与
 * keyAction）**。聚合初始化尾缺省 NULL=不启用。 */
typedef bool (*AppPageKeyRawFn)(uint8_t key, uint8_t gesture);

typedef struct
{
    AppPageCreateFn create;
    AppPageEventFn onEvent;
    AppPageKeyFn keyAction;
    /* 按键上下文（KeyCtx，尾缺省=CTX_GLOBAL）：静态 ctx + 可选动态 ctxMode
     * （收音机按搜索模式 / 网收按视图 / 轮盘 overlay 态）。 */
    uint8_t ctx;
    uint8_t (*ctxMode)(void);
    /* 输入锁（互审 P0-4）：1=配置页——独立键1..3 的动作全吞（防配置途中跳页/误触发），
     * 键4（拨轮中键）**按原生拨轮语义**执行，不查绑定表 → 无论用户怎么改绑，
     * 配置页的「选中/返回」永远可达（恢复入口不被改绑锁死）。 */
    uint8_t keyLock;
    /* 原始键直通（2026-10-28 ETM 批新增，**置尾**保既有页面位置初始化零改动）：
     * 独立键1..3+手势在绑定矩阵解析**之前**交给页面——覆盖层态的固定键语义
     * （如 ETM 层键2=清空/键3=重扫）不走用户绑定矩阵（新层无既有习惯，语义
     * 恒定不随改绑漂移）。key=1..3（键4=拨轮走 DialEvent 链不进此钩子）、
     * gesture=KeyGesture。NULL=不启用（聚合尾缺省）。 */
    AppPageKeyRawFn keyRaw;
} AppPage;

/* 登记首页（go_home 的目的地，如菜单页） */
void app_ui_set_home(const AppPage *page);
void app_ui_set_go_watch(void (*fn)(const AppPage *next)); /* §17.2-B：切页观察者（go_internal 在 create 前回调——跨页组件 layer_top 去留决策点） */

/* 加载第一屏（无动画、无节流；启动动画页作第一屏） */
void app_ui_init(const AppPage *first);

/* 拨轮事件统一入口（main.cpp 的 DialEncoder 回调直接转发） */
void app_ui_handle_event(DialEvent ev, int8_t steps);

/* 物理按键事件统一入口（docs/物理按键与全场景绑定方案.md §8：上下文矩阵查表→分发）
 * key=1..4（键4=拨轮中键，由 DialEncoder 事件驱动，不经本入口）；gesture 取
 * HwKeys.h KeyGesture（uint8_t 防头耦合） */
void app_ui_handle_key(uint8_t key, uint8_t gesture);

/* 当前页上下文（KeyCtx 值）：overlay 优先 → 页 ctxMode → 页 ctx → CTX_GLOBAL。
 * 供设置页显示当前生效值用。 */
uint8_t app_ui_current_ctx(void);

/* 已发布的上下文快照（**采样侧只读这个**）：UI 侧定时发布（≤200ms 延迟），
 * 采样任务不得回调页面取业务锁（互审 P1-8）。 */
uint8_t app_ui_ctx_snapshot(void);
void app_ui_publish_ctx(void); /* UI 侧调用：重算并发布快照 */

/* 轻提示（layer_top 浮层，1.8s 自动消失）：用户自定义动作在当前页无实现时用一次 */
void app_ui_toast(const char *msg);

/* 当前页指针（收藏页返回栈/调试用；AppUI 内部 s_page 只读暴露） */
const AppPage *app_ui_current_page(void);

/* 最近一次本地输入时刻（millis()；拨轮事件/物理按键统一入口打点）。
 * 远程控制执行器「本地优先」判据用（docs/远程控制方案.md §5.3：500ms 内有本地
 * 输入则延后一拍，不与手动操作抢页）。任意任务可读（uint32 单写者对齐读）。 */
uint32_t app_ui_last_input_ms(void);

/* 切页（节流：上一段切换动画未完则丢弃本次请求） */
void app_ui_go(const AppPage *page, lv_screen_load_anim_t anim, uint32_t ms);

/* 回首页（动画结束时旧页 auto_del） */
void app_ui_go_home(lv_screen_load_anim_t anim, uint32_t ms);

/* 通用"开发中"占位页（标题可传；短按或旋转返回首页） */
void app_ui_open_placeholder(const char *title);
