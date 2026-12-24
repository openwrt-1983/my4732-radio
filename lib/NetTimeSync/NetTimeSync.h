/**
 * @file NetTimeSync.h
 * @brief 网络对时公共方法（§17.13e，用户拍板：标准 NTP+公共封装）
 *
 * 崩溃教训（§17.13d）：netRadioTask 栈水位 12452B/14K 仅余 1.9K——在该任务上下文
 * 调 configTzTime（esp_netif_sntp 初始化+DNS 链，栈耗 2-4K+）= 爆栈死循环（51-54
 * 循环重启根因）。安全画像=Weather 任务（8K 专任务，数月无事故）。
 *
 * 本模块：kick() 只置原子旗（任意任务上下文零栈耗）；专用一次性任务（8K，Weather
 * 同款画像）消费旗执行 configTzTime 并轮询同步成功后自删——RAM 仅对时窗口占用。
 */
#pragma once
#include <stdbool.h>

void netimesync_init(void);  /* setup 末尾调一次（初始化防重入旗；幂等） */
void netimesync_kick(void);  /* 触发对时（任意上下文安全；时钟已准/任务在跑=空操作） */
bool netimesync_valid(void); /* 时钟已准（1970 判定） */
