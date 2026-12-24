/**
 * @file subsync_stub.cpp
 * @brief SubSync 请求层假体（PC 模拟器专用）：真机实现在 src/main.cpp（netSvc 上下文）。
 *
 * 提供：
 *  - subSyncPrecheck/ForceRequest/ForceCancel 空实现（场景直接注态）；
 *  - subSyncSimSet：场景注 phase/result/msg（进度由 radioSubSimProgress 注）。
 */
#include "SubSync.h"
#include "RadioSub.h"
#include "PodSub.h"

extern "C" uint8_t subSyncPrecheck(uint8_t, char *msg, uint32_t cap)
{
    if (msg && cap) msg[0] = 0;
    return SUB_OK;
}

extern "C" uint8_t subSyncForceRequest(uint8_t kind)
{
    subSyncStateSet(SUB_PHASE_RUN, kind, SUB_OK, "刷新中");
    return SUB_OK;
}

extern "C" void subSyncForceCancel(void) {}

/* ===== 场景注态 ===== */
extern "C" void subSyncSimSet(uint8_t phase, uint8_t kind, uint8_t result, const char *msg)
{
    subSyncStateSet(phase, kind, result, msg);
}
