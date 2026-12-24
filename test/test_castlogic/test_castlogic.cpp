/**
 * @file test_castlogic.cpp
 * @brief 音频推送纯逻辑单测（CastServiceLogic.h：水位判据/抢页例外/重试节流/超时兜底）
 *
 * 音频推送终极形态方案.md §10 native 清单：水位边界（=阈值/差1/续播豁免语义位）、
 * 例外表（门户/熄屏/OTA/闹钟/Boot）、3s 重试节流、2s 交接兜底判据。
 */
#include <unity.h>
#include <string.h>
#include "CastServiceLogic.h"
#include "rtsp_meta_merge.h"

void setUp(void) {}
void tearDown(void) {}

/* ===== 水位判据（§7.1 三门；2026-10-19 校准 36K/9216/512K（轻量门 12K/4K）） ===== */
/* ===== §7.9 刀C2：播放槽打包+STOP 清槽新旧判据 ===== */
void test_play_pack_roundtrip(void)
{
    uint64_t p = cast_play_pack(123456, 7, 3);
    TEST_ASSERT_EQUAL_UINT32(123456, cast_play_ms(p));
    TEST_ASSERT_EQUAL_INT32(7, cast_play_cat(p));
    TEST_ASSERT_EQUAL_INT32(3, cast_play_idx(p));
    /* 负值（上次分类 -1）往返 */
    p = cast_play_pack(999, -1, -1);
    TEST_ASSERT_EQUAL_INT32(-1, cast_play_cat(p));
    TEST_ASSERT_EQUAL_INT32(-1, cast_play_idx(p));
    /* 空槽：pack==0 解码 cat=-2 哨兵（与旧 s_playReqCat=-2 语义对齐） */
    TEST_ASSERT_EQUAL_INT32(-2, cast_play_cat(0));
    TEST_ASSERT_FALSE(cast_play_survives_stop(0, 100));
}

void test_play_survives_stop_ordering(void)
{
    /* 旧播放意图（ms 早于停止）被清 */
    TEST_ASSERT_FALSE(cast_play_survives_stop(cast_play_pack(100, 1, 0), 200));
    /* 新播放意图（ms 晚于停止）存活——接管链竞态核心场景 */
    TEST_ASSERT_TRUE(cast_play_survives_stop(cast_play_pack(300, 1, 0), 200));
    /* 同毫秒：存活（误放一次无害，误杀一次=选台无声） */
    TEST_ASSERT_TRUE(cast_play_survives_stop(cast_play_pack(200, 1, 0), 200));
    /* 49.7 天回绕：play 在回绕前、stop 在回绕后（差小）→ play 更旧应被清；反向判新存活 */
    TEST_ASSERT_FALSE(cast_play_survives_stop(cast_play_pack(0xFFFFFFF0u, 1, 0), 20));
    TEST_ASSERT_TRUE(cast_play_survives_stop(cast_play_pack(20, 1, 0), 0xFFFFFFF0u));
}

void test_mem_admit_pass(void)
{
    TEST_ASSERT_TRUE(cast_mem_admit_calc(40000, 16384, 512 * 1024));
    TEST_ASSERT_TRUE(cast_mem_admit_calc(600000, 200000, 4 * 1024 * 1024));
}
void test_mem_admit_real_device_steady_state(void)
{
    /* 2.23.156 真机开机稳态（服务常驻模型）：旧门 60K/40K 在此恒拒=时序死锁，
     * 校准后必须放行（free=76K/最大块<40K 具体值待拒绝日志回填/PSRAM 6.5M） */
    TEST_ASSERT_TRUE(cast_mem_admit_calc(76 * 1024, 30 * 1024, 6500 * 1024));
}
void test_mem_admit_boundary_exact(void)
{
    /* 2.25.36：会话任务合并 + 12K 竞技场后门口径 36000/9216→16000/4096 */
    TEST_ASSERT_TRUE(cast_mem_admit_calc(16000, 4096, 512 * 1024)); /* 恰=阈值：含（≥） */
}
void test_mem_admit_off_by_one(void)
{
    TEST_ASSERT_FALSE(cast_mem_admit_calc(15999, 4096, 512 * 1024));
    TEST_ASSERT_FALSE(cast_mem_admit_calc(16000, 4095, 512 * 1024));
    TEST_ASSERT_FALSE(cast_mem_admit_calc(16000, 4096, 512 * 1024 - 1));
}
void test_mem_admit_int_free_dominates(void)
{
    /* 最大块富余不能救内部堆总量不足（135 栈溢出教训：连续性门独立） */
    TEST_ASSERT_FALSE(cast_mem_admit_calc(10000, 200000, 4 * 1024 * 1024));
}
void test_mem_admit_largest_dominates(void)
{
    /* 总量富余不能救连续块不足：9216=首笔 rtsp client 8192+边；audio_recv 为 SETUP 期第二笔，双梯
     * 4096 末档属 2.23.131 实证包线，门不再下探覆盖 */
    TEST_ASSERT_FALSE(cast_mem_admit_calc(200000, 4095, 4 * 1024 * 1024)); /* 2.25.36：门槛 4096 */
}

/* ===== AP 抢占-收敛门（2.26.1）：网收 TLS 碎片态拆除后 largest≈3188 → 2816 放行 ===== */
void test_mem_admit_ap_settled_pass(void)
{
    TEST_ASSERT_TRUE(cast_mem_admit_calc_ap_settled(20816, 3188, 6500 * 1024)); /* v4 真机采样 */
    TEST_ASSERT_TRUE(cast_mem_admit_calc_ap_settled(16000, 2816, 512 * 1024));  /* 恰=阈值 */
    /* 通用门同输入必须拒（AP 专用门是唯一放行路径） */
    TEST_ASSERT_FALSE(cast_mem_admit_calc(20816, 3188, 6500 * 1024));
}
void test_mem_admit_ap_settled_reject(void)
{
    TEST_ASSERT_FALSE(cast_mem_admit_calc_ap_settled(15999, 2816, 512 * 1024));
    TEST_ASSERT_FALSE(cast_mem_admit_calc_ap_settled(16000, 2815, 512 * 1024));
    TEST_ASSERT_FALSE(cast_mem_admit_calc_ap_settled(16000, 2816, 512 * 1024 - 1));
}

/* ===== 轻量准入门（§7.6 v2 刀1 窄化：largest 撤判——管线/任务驻留时 DLNA
 * 边际分配全是散块，largest 参判是误伤（23096/3316 采样来自重门，轻门输入
 * 待门点标签实测回填）；
 * 「任务在位」前提由调用点 netradio_task_running() 承担，不在纯判据内） ===== */
void test_mem_admit_light_pass(void)
{
    TEST_ASSERT_TRUE(cast_mem_admit_calc_light(22 * 1024, 5200 * 1024)); /* 真机僵态实锚值 */
    TEST_ASSERT_TRUE(cast_mem_admit_calc_light(12000, 512 * 1024)); /* 恰=阈值 */
}
void test_mem_admit_light_boundary(void)
{
    TEST_ASSERT_FALSE(cast_mem_admit_calc_light(11999, 512 * 1024));
    TEST_ASSERT_FALSE(cast_mem_admit_calc_light(12000, 512 * 1024 - 1));
}

/* ===== 终态全收判定纯函数（§7.6 v2 刀3；互审四轮 P1-7 可测化） ===== */
void test_collect_busy_combos(void)
{
    /* 在用信号任一命中=busy */
    TEST_ASSERT_TRUE(cast_collect_busy(false, true,  false, false, false, false, false)); /* 在播 */
    TEST_ASSERT_TRUE(cast_collect_busy(false, false, true,  false, false, false, false)); /* 暂停 */
    TEST_ASSERT_TRUE(cast_collect_busy(false, false, false, true,  false, false, false)); /* ext 会话 */
    TEST_ASSERT_TRUE(cast_collect_busy(false, false, false, false, true,  false, false)); /* 待播 */
    TEST_ASSERT_TRUE(cast_collect_busy(false, false, false, false, false, true,  false)); /* 选台在队 */
    TEST_ASSERT_TRUE(cast_collect_busy(false, false, false, false, false, false, true));  /* ext 意图 */
    TEST_ASSERT_TRUE(cast_collect_busy(true,  false, false, false, false, false, false)); /* 卸载在飞 */
}
void test_collect_busy_idle_collects(void)
{
    /* 页活不算 busy：音频对象 13K 正是要收的（页内重播走 ensureAudio 重建） */
    TEST_ASSERT_FALSE(cast_collect_busy(false, false, false, false, false, false, false));
}
void test_task_exit_blocked_combos(void)
{
    TEST_ASSERT_TRUE(cast_task_exit_blocked(false, true,  false, false, false)); /* 页活留存 */
    TEST_ASSERT_TRUE(cast_task_exit_blocked(false, false, true,  false, false)); /* bg 偏好挡 */
    TEST_ASSERT_TRUE(cast_task_exit_blocked(false, false, false, true,  false)); /* 音频未收=防孤儿 */
    TEST_ASSERT_TRUE(cast_task_exit_blocked(false, false, false, false, true));  /* ext 意图 */
    TEST_ASSERT_TRUE(cast_task_exit_blocked(true,  false, false, false, false)); /* ext 会话 */
    TEST_ASSERT_FALSE(cast_task_exit_blocked(false, false, false, false, false)); /* 全收后可退 */
}

/* ===== 推送结束自动回页判定（方案 v1.1 §2.0；互审 P0-1/P0-2/P1-1/P1-5 回归） ===== */
void test_return_grace_window(void)
{
    const uint32_t DUE = 3000;
    /* 宽限中（now<due）不回 */
    TEST_ASSERT_FALSE(cast_return_decide(2000, DUE, false, true, true, false, false, false, false));
    /* 到期+全绿=回 */
    TEST_ASSERT_TRUE(cast_return_decide(3000, DUE, false, true, true, false, false, false, false));
    /* 无窗（due=0）不回 */
    TEST_ASSERT_FALSE(cast_return_decide(9999, 0, false, true, true, false, false, false, false));
    /* 回绕安全（now 刚过 wrap） */
    TEST_ASSERT_TRUE(cast_return_decide(100, DUE - 2900, false, true, true, false, false, false, false));
}
void test_return_session_live_cancels(void)
{
    const uint32_t DUE = 3000;
    /* 会话活（重连/交接在途）=不回（P0-1 回页反杀重连） */
    TEST_ASSERT_FALSE(cast_return_decide(5000, DUE, true, true, true, false, false, false, false));
}
void test_return_offcastpage_cancels(void)
{
    const uint32_t DUE = 3000;
    /* 用户已自行离页=不回（意图优先） */
    TEST_ASSERT_FALSE(cast_return_decide(5000, DUE, false, false, true, false, false, false, false));
}
void test_return_screenoff_pending_not_go(void)
{
    const uint32_t DUE = 3000;
    /* 熄屏=不回（调用方挂起顺延；P1-1 看片熄屏主场景） */
    TEST_ASSERT_FALSE(cast_return_decide(5000, DUE, false, true, true, true, false, false, false));
    /* OTA/闹钟=不回 */
    TEST_ASSERT_FALSE(cast_return_decide(5000, DUE, false, true, true, false, true, false, false));
    TEST_ASSERT_FALSE(cast_return_decide(5000, DUE, false, true, true, false, false, true, false));
}
void test_return_target_invalid(void)
{
    const uint32_t DUE = 3000;
    /* 目标无效（无记录/==castPage/==当前页，P1-3/P1-5-A livelock 回归）=不回 */
    TEST_ASSERT_FALSE(cast_return_decide(5000, DUE, false, true, false, false, false, false, false));
}
void test_return_recent_input_blocks(void)
{
    const uint32_t DUE = 3000;
    /* 1s 内有本地输入=不回（P2-1 用户正在操作） */
    TEST_ASSERT_FALSE(cast_return_decide(5000, DUE, false, true, true, false, false, false, true));
}

/* ===== 抢页例外表（§4.2，D1 默认案） ===== */
void test_takeover_normal_pages(void)
{
    TEST_ASSERT_TRUE(cast_takeover_allowed(CAST_PAGE_OTHER, false, false, false));
}
void test_takeover_special_pages_blocked(void)
{
    TEST_ASSERT_FALSE(cast_takeover_allowed(CAST_PAGE_PORTAL, false, false, false));
    TEST_ASSERT_FALSE(cast_takeover_allowed(CAST_PAGE_BOOT, false, false, false));
}
void test_takeover_global_states_blocked(void)
{
    TEST_ASSERT_FALSE(cast_takeover_allowed(CAST_PAGE_OTHER, true, false, false));  /* 熄屏：不亮屏 */
    TEST_ASSERT_FALSE(cast_takeover_allowed(CAST_PAGE_OTHER, false, true, false));  /* OTA 中 */
    TEST_ASSERT_FALSE(cast_takeover_allowed(CAST_PAGE_OTHER, false, false, true));  /* 闹钟响铃 */
}
void test_takeover_combined_priority(void)
{
    /* 多例外叠加：任一命中即挂起 */
    TEST_ASSERT_FALSE(cast_takeover_allowed(CAST_PAGE_PORTAL, true, true, true));
}

/* ===== 重试节流（§3.2：就绪沿立即+失败 3s 周期） ===== */
void test_retry_wifi_edge_immediate(void)
{
    TEST_ASSERT_TRUE(cast_retry_due(100000, 99900, true)); /* 差 100ms 也放行（就绪沿优先） */
}
void test_retry_period_3s(void)
{
    TEST_ASSERT_FALSE(cast_retry_due(100000, 98000, false)); /* 差 2s：节流 */
    TEST_ASSERT_TRUE(cast_retry_due(100000, 97000, false));  /* 差 3s：到点 */
    TEST_ASSERT_TRUE(cast_retry_due(1000, 0, false));        /* 首次（无锚）：立即 */
}

/* ===== 交接超时兜底（§6.3：2s 预算） ===== */
void test_take_timeout_budget(void)
{
    TEST_ASSERT_FALSE(cast_take_timeout(100000, 98001, false)); /* 差 1999ms：预算内不触发 */
    TEST_ASSERT_TRUE(cast_take_timeout(100000, 98000, false));  /* 差 2000ms（≥2s）：兜底触发 */
    TEST_ASSERT_FALSE(cast_take_timeout(100000, 90000, true));  /* 已播放：永不超时 */
    TEST_ASSERT_FALSE(cast_take_timeout(100000, 0, false));     /* 无交接在途 */
}

/* ===== 服务可见性门（§7.7.3 C6；互审 v2：free 20000+largest 8192+psram 512K） ===== */
void test_mem_admit_visible_pass(void)
{
    /* DLNA ctx PSRAM 化后服务常驻内部堆 ≈12.5K：20K=12.5K+7.5K 余量 */
    TEST_ASSERT_TRUE(cast_mem_admit_calc_visible(20000, 8192, 512 * 1024));
    TEST_ASSERT_TRUE(cast_mem_admit_calc_visible(31000, 16384, 4 * 1024 * 1024));
}
void test_mem_admit_visible_boundary(void)
{
    /* 2.26.0：dlna_srv 栈迁 PSRAM 后可见门 20000/8192→16000/4096 */
    TEST_ASSERT_FALSE(cast_mem_admit_calc_visible(15999, 4096, 512 * 1024)); /* free 差 1 */
    TEST_ASSERT_FALSE(cast_mem_admit_calc_visible(16000, 4095, 512 * 1024)); /* largest 差 1 */
    TEST_ASSERT_FALSE(cast_mem_admit_calc_visible(16000, 4096, 512 * 1024 - 1)); /* psram 差 1 */
    TEST_ASSERT_TRUE(cast_mem_admit_calc_visible(16000, 4096, 512 * 1024)); /* 恰=阈值 */
}

/* ===== AirPlay 侦听栈起栈门（2026-11-05；26K=实测驻留 22,044B+4K 余量；互审 v2） ===== */
void test_mem_admit_ap_visible_pass(void)
{
    /* 2026-11-05 COM44 真机取证值：待机稳态 intFree 31,236~33,744 必须放行
     * （旧重门 36K 恒拒=ap=DEAD「AirPlay 完全不可用」根因） */
    TEST_ASSERT_TRUE(cast_mem_admit_calc_ap_visible(31236, 14324, 8207208));
    TEST_ASSERT_TRUE(cast_mem_admit_calc_ap_visible(33744, 14324, 512 * 1024));
    /* 恰=阈值 */
    TEST_ASSERT_TRUE(cast_mem_admit_calc_ap_visible(26000, 8192, 512 * 1024));
    TEST_ASSERT_TRUE(cast_mem_admit_calc_ap_visible(40000, 20000, 4 * 1024 * 1024));
}
void test_mem_admit_ap_visible_boundary(void)
{
    TEST_ASSERT_FALSE(cast_mem_admit_calc_ap_visible(25999, 8192, 512 * 1024)); /* free 差 1 */
    TEST_ASSERT_FALSE(cast_mem_admit_calc_ap_visible(26000, 8191, 512 * 1024)); /* largest 差 1 */
    TEST_ASSERT_FALSE(cast_mem_admit_calc_ap_visible(26000, 8192, 512 * 1024 - 1)); /* psram 差 1 */
    /* 真机实测拒绝区（旧重门失败维）：free 过但 largest 不足仍拒 */
    TEST_ASSERT_FALSE(cast_mem_admit_calc_ap_visible(33744, 8191, 8207208));
}

/* ===== AirPlay 信号名解析（§7.7.1 C2；四态） ===== */
void test_ap_resolve_name(void)
{
    char out[64];
    /* NVS 自定义名优先 */
    TEST_ASSERT_EQUAL_STRING("客厅音箱", cast_ap_resolve_name(out, sizeof(out), true, "客厅音箱", "MyRadio-AABB"));
    /* NVS 存量恰为默认名 "MyRadio" → 视同无自定义走后缀名（C2 特判） */
    TEST_ASSERT_EQUAL_STRING("MyRadio-AABB", cast_ap_resolve_name(out, sizeof(out), true, "MyRadio", "MyRadio-AABB"));
    /* NVS 无键 → 后缀名 */
    TEST_ASSERT_EQUAL_STRING("MyRadio-AABB", cast_ap_resolve_name(out, sizeof(out), false, "", "MyRadio-AABB"));
    /* NVS 空串值 → 后缀名 */
    TEST_ASSERT_EQUAL_STRING("MyRadio-AABB", cast_ap_resolve_name(out, sizeof(out), true, "", "MyRadio-AABB"));
}

/* ===== METADATA 合并语义（§7.7.2 C3；三形态+切歌） ===== */
void test_meta_merge_progress_only_keeps_title(void)
{
    char title[64] = "旧歌", artist[64] = "旧歌手", album[64] = "旧专辑";
    uint32_t pos = 0, dur = 0;
    rtsp_metadata_t m;
    memset(&m, 0, sizeof(m));
    m.has_progress = true; /* 周期 progress：文本恒空 */
    m.position_secs = 42;
    m.duration_secs = 200;
    m.has_duration = true; /* §7.9 码审 P1-3：progress 头自带 start/end=有效时长 */
    cast_meta_merge(title, artist, album, &pos, &dur, &m);
    TEST_ASSERT_EQUAL_STRING("旧歌", title);   /* 标题不被冲空（真机空白根因） */
    TEST_ASSERT_EQUAL_STRING("旧歌手", artist);
    TEST_ASSERT_EQUAL_UINT32(42, pos);
    TEST_ASSERT_EQUAL_UINT32(200, dur);
}
void test_meta_merge_text_replaces_all(void)
{
    char title[64] = "旧歌", artist[64] = "旧歌手", album[64] = "旧专辑";
    uint32_t pos = 100, dur = 300;
    rtsp_metadata_t m;
    memset(&m, 0, sizeof(m));
    m.has_text = true; /* 切歌 DMAP：新曲只有 title（无 artist/album） */
    snprintf(m.title, sizeof(m.title), "新歌");
    cast_meta_merge(title, artist, album, &pos, &dur, &m);
    TEST_ASSERT_EQUAL_STRING("新歌", title);
    TEST_ASSERT_EQUAL_STRING("", artist); /* 不残留旧歌手（P2-3） */
    TEST_ASSERT_EQUAL_STRING("", album);
    TEST_ASSERT_EQUAL_UINT32(100, pos);   /* 文本事件不动进度（P2-2） */
    TEST_ASSERT_EQUAL_UINT32(300, dur);
}
void test_meta_merge_full_text_and_progress(void)
{
    char title[64] = "", artist[64] = "", album[64] = "";
    uint32_t pos = 0, dur = 0;
    rtsp_metadata_t m;
    memset(&m, 0, sizeof(m));
    m.has_text = true;
    m.has_progress = true; /* 同请求 progress 头+DMAP 体 */
    m.has_duration = true; /* P1-3：时长仅在事件真携带时落 */
    snprintf(m.title, sizeof(m.title), "歌");
    snprintf(m.artist, sizeof(m.artist), "手");
    snprintf(m.album, sizeof(m.album), "辑");
    m.position_secs = 7;
    m.duration_secs = 99;
    cast_meta_merge(title, artist, album, &pos, &dur, &m);
    TEST_ASSERT_EQUAL_STRING("歌", title);
    TEST_ASSERT_EQUAL_STRING("手", artist);
    TEST_ASSERT_EQUAL_STRING("辑", album);
    TEST_ASSERT_EQUAL_UINT32(7, pos);
    TEST_ASSERT_EQUAL_UINT32(99, dur);
}
/* §7.9 码审 P1-3：bplist 只带 elapsed（has_duration=false）不得把已知时长清零 */
void test_meta_merge_elapsed_only_keeps_dur(void)
{
    char title[64] = "歌", artist[64] = "", album[64] = "";
    uint32_t pos = 1, dur = 200;
    rtsp_metadata_t m;
    memset(&m, 0, sizeof(m));
    m.has_progress = true;   /* iOS 26 周期 bplist：只有 elapsed */
    m.position_secs = 42;
    m.duration_secs = 0;     /* duration 缺失=0 */
    cast_meta_merge(title, artist, album, &pos, &dur, &m);
    TEST_ASSERT_EQUAL_UINT32(42, pos);  /* 位置更新 */
    TEST_ASSERT_EQUAL_UINT32(200, dur); /* 时长保留（不清零） */
}

void test_meta_merge_ignore_empty_event(void)
{
    char title[64] = "保留", artist[64] = "", album[64] = "";
    uint32_t pos = 5, dur = 6;
    rtsp_metadata_t m;
    memset(&m, 0, sizeof(m)); /* 双标志皆空：纯 artwork 等无效事件 */
    cast_meta_merge(title, artist, album, &pos, &dur, &m);
    TEST_ASSERT_EQUAL_STRING("保留", title);
    TEST_ASSERT_EQUAL_UINT32(5, pos);
    TEST_ASSERT_EQUAL_UINT32(6, dur);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_mem_admit_pass);
    RUN_TEST(test_mem_admit_real_device_steady_state);
    RUN_TEST(test_mem_admit_boundary_exact);
    RUN_TEST(test_mem_admit_off_by_one);
    RUN_TEST(test_mem_admit_int_free_dominates);
    RUN_TEST(test_mem_admit_largest_dominates);
    RUN_TEST(test_mem_admit_light_pass);
    RUN_TEST(test_mem_admit_light_boundary);
    RUN_TEST(test_collect_busy_combos);
    RUN_TEST(test_collect_busy_idle_collects);
    RUN_TEST(test_task_exit_blocked_combos);
    RUN_TEST(test_takeover_normal_pages);
    RUN_TEST(test_takeover_special_pages_blocked);
    RUN_TEST(test_takeover_global_states_blocked);
    RUN_TEST(test_takeover_combined_priority);
    RUN_TEST(test_return_grace_window);
    RUN_TEST(test_return_session_live_cancels);
    RUN_TEST(test_return_offcastpage_cancels);
    RUN_TEST(test_return_screenoff_pending_not_go);
    RUN_TEST(test_return_target_invalid);
    RUN_TEST(test_return_recent_input_blocks);
    RUN_TEST(test_retry_wifi_edge_immediate);
    RUN_TEST(test_retry_period_3s);
    RUN_TEST(test_take_timeout_budget);
    RUN_TEST(test_mem_admit_visible_pass);
    RUN_TEST(test_mem_admit_visible_boundary);
    RUN_TEST(test_mem_admit_ap_settled_pass);
    RUN_TEST(test_mem_admit_ap_settled_reject);
    RUN_TEST(test_mem_admit_ap_visible_pass);
    RUN_TEST(test_mem_admit_ap_visible_boundary);
    RUN_TEST(test_ap_resolve_name);
    RUN_TEST(test_meta_merge_progress_only_keeps_title);
    RUN_TEST(test_meta_merge_text_replaces_all);
    RUN_TEST(test_meta_merge_full_text_and_progress);
    RUN_TEST(test_meta_merge_ignore_empty_event);
    RUN_TEST(test_meta_merge_elapsed_only_keeps_dur);
    RUN_TEST(test_play_pack_roundtrip);
    RUN_TEST(test_play_survives_stop_ordering);
    return UNITY_END();
}
