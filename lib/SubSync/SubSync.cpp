/**
 * @file SubSync.cpp
 * @brief 订阅强制刷新状态存储 + 纯函数（docs/播放中刷新订阅方案.md §4.1）
 */
#include "SubSync.h"

#include <string.h>

static SubSyncState s_state; /* 单写者=netSvc 任务；读方=LVGL 轮询/输入门 */
static volatile bool s_uiOpen = false;

bool subSyncForceActive(void)
{
    uint8_t p = s_state.phase;
    return p == SUB_PHASE_PREPARE || p == SUB_PHASE_RUN;
}

void subSyncSetUIOpen(bool open) { s_uiOpen = open; }
bool subSyncUIOpen(void) { return s_uiOpen; }
bool subSyncInputBlocked(void) { return subSyncForceActive() || s_uiOpen; }

void subSyncStateGet(SubSyncState *out)
{
    if (!out)
        return;
    /* 逐字段拷（phase 最后读：与写侧「先 msg 后 phase」配对，降低撕裂） */
    char m[sizeof(s_state.msg)];
    memcpy(m, s_state.msg, sizeof(m));
    out->kind = s_state.kind;
    out->result = s_state.result;
    out->attach = s_state.attach;
    out->msg[sizeof(out->msg) - 1] = 0;
    memcpy(out->msg, m, sizeof(m));
    out->msg[sizeof(out->msg) - 1] = 0;
    out->phase = s_state.phase;
}

void subSyncStateSet(uint8_t phase, uint8_t kind, uint8_t result, const char *msg)
{
    subSyncStateSetAttach(0); /* 常规路径清挂靠 */
    s_state.kind = kind;
    s_state.result = result;
    if (msg)
    {
        strncpy(s_state.msg, msg, sizeof(s_state.msg) - 1);
        s_state.msg[sizeof(s_state.msg) - 1] = 0;
    }
    else
        s_state.msg[0] = 0;
    s_state.phase = phase; /* 最后写：读侧见 phase 即见完整 msg */
}

void subSyncStateSetAttach(uint8_t attach)
{
    s_state.attach = attach;
}

int subSyncStagePct(uint8_t kind, uint8_t stage, int32_t got, int32_t total)
{
    int pct = 0;
    if (kind == SUB_KIND_RADIO)
    {
        if (stage == SUB_STAGE_PARSE)
            pct = 75; /* 下载完成后的解析/应用段固定档（避免字节%回退） */
        else if (stage == SUB_STAGE_APPLY)
            pct = 90;
        else if (total > 0)
        {
            int64_t v = (int64_t)got * 100 / total;
            pct = (int)v;
        }
        else
        {
            switch (stage)
            {
            case SUB_STAGE_CONNECT: pct = 5; break;
            case SUB_STAGE_DOWNLOAD: pct = 15; break;
            default: pct = 0; break;
            }
        }
    }
    else if (kind == SUB_KIND_POD)
    {
        if (stage == SUB_STAGE_PARSE)
            pct = 75;
        else if (stage == SUB_STAGE_APPLY)
            pct = 90;
        else if (total > 0)
        {
            int64_t v = 15 + (int64_t)55 * got / total;
            pct = (int)v;
        }
        else
        {
            switch (stage)
            {
            case SUB_STAGE_CONNECT: pct = 5; break;
            case SUB_STAGE_DOWNLOAD: pct = 20; break;
            default: pct = 0; break;
            }
        }
    }
    if (pct < 0)
        pct = 0;
    if (pct > 100)
        pct = 100;
    return pct;
}

const char *subSyncResultText(uint8_t result)
{
    switch (result)
    {
    case SUB_OK: return "完成";
    case SUB_ERR_NO_URL: return "未配置订阅地址";
    case SUB_ERR_OTA: return "升级进行中";
    case SUB_ERR_ALARM: return "响铃中";
    case SUB_ERR_SUPPRESS: return "推送窗口占用中";
    case SUB_ERR_WIFI: return "WiFi 未连接";
    case SUB_ERR_MEM_TASK: return "内存不足";
    case SUB_ERR_MEM_PSRAM: return "内存不足";
    case SUB_ERR_HTTP: return "网络错误";
    case SUB_ERR_PARSE: return "目录解析失败";
    case SUB_ERR_TIMEOUT: return "刷新超时";
    case SUB_ERR_CANCEL: return "已取消";
    case SUB_ERR_BUSY: return "刷新进行中";
    case SUB_ERR_RESTORE: return "恢复播放失败";
    default: return "刷新失败";
    }
}
