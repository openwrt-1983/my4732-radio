/* 在线电台目录同步实现（docs/闹钟SSB与在线电台目录方案.md §3.3）
 * 内存纪律（互审 P2-8）：单类解析→NetStationRec 数组→doc.clear/body 释放→再导入，
 * 峰值取解析/导入两阶段较大者而非叠加。CAS base（P1-8）：configNetVersion 紧邻读取，
 * CONFLICT 重读重试一轮；成功后 netradio_catalog_reload()。 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "RbSync.h"
#include "RbSyncLogic.h"

#if ARDUINO /* 固件侧实现；native 只测 RbSyncLogic */

#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include "OtaAgent.h"   /* ota_get_base_url（v3 起仅为目录源回落兼容） */
#include "OtaUrl.h"     /* dirurl 校验（附录 P v3：与 OTA 同规则、独立存储） */
#include "ConfigStore.h"
#include "NetRadio.h"   /* netradio_catalog_reload */

#define RB_NS "rbsync"
#define RB_MANIFEST_TIMEOUT_MS 5000
#define RB_CAT_TIMEOUT_MS 8000
#define RB_MAX_CATS RB_SYNC_SLOTS /* 在线类位预算（≤2 常用，上限防御，P1-5 类位共享 8） */
#define RB_HTTP_BUF_HINT 32768

static Preferences s_prefs;
static bool s_open = false;
static volatile bool s_pending = false;
static bool s_lastOk = true;

void rb_sync_request(void) { s_pending = true; }
bool rb_sync_pending(void) { return s_pending; }

/* ===== 目录源配置（附录 P v3 解耦；局部 Preferences——s_prefs 属 netSvc 任务，勿跨任务） ===== */
bool rb_get_dir_url(char *buf, size_t cap)
{
    if (!buf || cap == 0)
        return false;
    buf[0] = 0;
    Preferences p;
    if (!p.begin(RB_NS, true))
        return false;
    p.getString("dirurl", buf, cap);
    return buf[0] != 0;
}

bool rb_set_dir_url(const char *url)
{
    char clean[112];
    int reason = 0;
    if (!otaUrlValidate(url, clean, sizeof(clean), &reason))
        return false;
    Preferences p;
    if (!p.begin(RB_NS, false))
        return false;
    if (reason == OTA_URL_OK_CLEAR)
    {
        p.remove("dirurl");
        return true; /* 清除=回跟随模式（非破坏性） */
    }
    return p.putString("dirurl", clean) > 0;
}

/* ===== 播放源视图归属（方案 §3.2/§9）：本地实例独立 NVS 读写，不碰 s_open 共享态 ===== */
/* 2.23.90 槽位缓存：rb_sync_cat_id 被 UI 列表重绘逐行逐帧调用（repaintLists→
 * src_cat_count/at→srcBuildSubMaskLocked 每槽一次 NVS 开-读-关），快速换台=UI 线程
 * NVS 风暴（真机 89 第 5 崩 StoreProhibited 实锤崩在 nvs 读内+loopGap 500ms 卡顿源）。
 * NVS 读一次进 RAM，写点全清失效（写低频，全清无妨）。 */
static int32_t s_slotCache[RB_MAX_CATS];
static bool s_slotCacheValid[RB_MAX_CATS] = {false, false, false, false};
static void rbSlotCacheInvalidate(void)
{
    for (int i = 0; i < RB_MAX_CATS; i++)
        s_slotCacheValid[i] = false;
}

int rb_sync_cat_id(int slot)
{
    if (slot < 0 || slot >= RB_MAX_CATS)
        return -1;
    if (s_slotCacheValid[slot])
        return (int)s_slotCache[slot];
    Preferences p;
    if (!p.begin(RB_NS, true))
        return -1;
    char key[8];
    snprintf(key, sizeof(key), "cat%d", slot);
    int32_t id = (int32_t)p.getULong(key, 0);
    p.end();
    s_slotCache[slot] = id;
    s_slotCacheValid[slot] = true;
    return id > 0 ? (int)id : -1;
}

void rb_sync_forget(int catId)
{
    if (catId <= 0)
        return;
    Preferences p;
    if (!p.begin(RB_NS, false))
        return;
    char key[8];
    for (int i = 0; i < RB_MAX_CATS; i++)
    {
        snprintf(key, sizeof(key), "cat%d", i);
        if ((int32_t)p.getULong(key, 0) == (int32_t)catId)
            p.remove(key); /* 悬挂槽清除：防 configAddNetCat id 复用被误判为订阅类 */
    }
    p.end();
    rbSlotCacheInvalidate(); /* 2.23.90 缓存失效 */
}

void rb_sync_forget_all(void)
{
    Preferences p;
    if (!p.begin(RB_NS, false))
        return;
    char key[8];
    for (int i = 0; i < RB_MAX_CATS; i++)
    {
        snprintf(key, sizeof(key), "cat%d", i);
        p.remove(key); /* 整域重建（reseed/文本导入）后类位全失效（互审 R4） */
    }
    p.end();
    rbSlotCacheInvalidate(); /* 2.23.90 缓存失效 */
}

bool rb_sync_info(char *verOut, int verCap, int *countOut, bool *lastOkOut)
{
    if (verOut && verCap > 0)
    {
        verOut[0] = '\0';
        if (s_open)
            s_prefs.getString("ver", verOut, verCap);
    }
    if (countOut)
        *countOut = s_open ? (int)s_prefs.getULong("cnt", 0) : 0;
    if (lastOkOut)
        *lastOkOut = s_lastOk;
    return s_open;
}

/* 拉取单类并整类覆盖导入；返回 1=成功 0=失败（跳过继续） */
static int syncOneCat(const char *base, const char *file, const char *name,
                      int wantCatId, int *idOut)
{
    HTTPClient http;
    String url = String(base) + "/netdir/" + file;
    http.begin(url);
    http.setTimeout(RB_CAT_TIMEOUT_MS);
    int code = http.GET();
    if (code != 200)
    {
        http.end();
        LOG_PRINTF("[rbsync] cat %s http=%d\n", name, code);
        return 0;
    }
    String body = http.getString();
    http.end();
    if (body.length() == 0 || body.length() > 64 * 1024)
    {
        LOG_PRINTF("[rbsync] cat %s bad size=%u\n", name, (unsigned)body.length());
        return 0;
    }

    /* 解析 + 逐条过滤（P1-7）：坏条丢弃计数，不整类拒绝 */
    JsonDocument doc;
    DeserializationError de = deserializeJson(doc, body);
    if (de != DeserializationError::Ok)
    {
        LOG_PRINTF("[rbsync] cat %s json=%s\n", name, de.c_str());
        return 0;
    }
    JsonArray lst = doc["st"].as<JsonArray>();
    int n = 0, skip = 0;
    NetStationRec *arr = (NetStationRec *)malloc(sizeof(NetStationRec) * 200);
    if (!arr)
    {
        LOG_PRINTLN("[rbsync] oom");
        return 0;
    }
    for (JsonObject o : lst)
    {
        if (n >= 200) break; /* 防御上限（类槽 128 + 余量） */
        const char *nm = o["name"] | "";
        const char *ul = o["url"] | "";
        int nb = 0;
        if (!rbValidName(nm, &nb) || !rbValidUrl(ul))
        {
            skip++;
            continue;
        }
        arr[n].id = 0;
        memset(arr[n].name, 0, sizeof(arr[n].name));
        memcpy(arr[n].name, nm, nb);
        snprintf(arr[n].url, sizeof(arr[n].url), "%s", ul);
        arr[n].status = 3; /* untested */
        n++;
    }
    doc.clear(); /* P2-8：JSON 树先释放再进导入（导入内部分配记录数组） */
    body = String(); /* body 释放 */

    if (n == 0)
    {
        LOG_PRINTF("[rbsync] cat %s empty (skip %d)\n", name, skip);
        free(arr);
        return 0;
    }

    /* CAS 导入（P1-8）：紧邻读 base，CONFLICT 重读重试一轮 */
    ConfigResult r;
    r.code = CFG_E_CONFLICT;
    for (int attempt = 0; attempt < 2 && r.code == CFG_E_CONFLICT; attempt++)
    {
        ConfigVersion baseV = configNetVersion();
        r = configNetImportCat(wantCatId, name, arr, n, baseV, idOut, NULL);
    }
    free(arr);
    if (r.code != CFG_OK)
    {
        LOG_PRINTF("[rbsync] cat %s import fail %d %s\n", name, (int)r.code, r.err);
        return 0;
    }
    LOG_PRINTF("[rbsync] cat %s -> id=%d n=%d (skip %d)\n", name, *idOut, n, skip);
    return 1;
}

bool rb_sync_once(void)
{
    if (!s_open)
    {
        if (!s_prefs.begin(RB_NS, false))
            return false;
        s_open = true;
    }
    if (WiFi.status() != WL_CONNECTED)
        return false;

    /* 目录源解析（附录 P v3）：显式 dirurl 优先，空则回落 OTA base（兼容老部署）。
     * src 指纹：换源后 ver 巧合相同也强制全量（同批发布常见）。 */
    char dirurl[112] = {0}, otabase[112] = {0};
    {
        Preferences p;
        if (p.begin(RB_NS, true))
            p.getString("dirurl", dirurl, sizeof(dirurl));
    }
    ota_get_base_url(otabase, sizeof(otabase));
    char base[112] = {0};
    int srcKind = rbResolveDirUrl(dirurl, otabase, base, sizeof(base));
    if (srcKind == 0)
        return false; /* 双空=目录同步关闭 */
    LOG_PRINTF("[rbsync] src=%s (%s)\n", base,
                  srcKind == 2 ? "explicit" : "follow-ota");

    bool force = s_pending;
    s_pending = false;
    {
        char srcSeen[112] = {0};
        s_prefs.getString("src", srcSeen, sizeof(srcSeen));
        if (strcmp(srcSeen, base) != 0)
            force = true; /* 源变更：无视 ver 强制全量（互审二轮 P1-2） */
    }

    /* 1) manifest */
    HTTPClient http;
    http.begin(String(base) + "/netdir/manifest.json");
    http.setTimeout(RB_MANIFEST_TIMEOUT_MS);
    int code = http.GET();
    if (code != 200)
    {
        http.end();
        LOG_PRINTF("[rbsync] manifest http=%d\n", code);
        s_lastOk = false;
        return false;
    }
    String body = http.getString();
    http.end();

    JsonDocument doc;
    DeserializationError de = deserializeJson(doc, body);
    body = String();
    if (de != DeserializationError::Ok)
    {
        LOG_PRINTF("[rbsync] manifest json=%s\n", de.c_str());
        s_lastOk = false;
        return false;
    }
    char ver[24] = {0};
    snprintf(ver, sizeof(ver), "%s", (const char *)(doc["ver"] | ""));
    if (!ver[0])
    {
        doc.clear();
        s_lastOk = false;
        return false;
    }

    /* 2) 版本比对（P2-9：手动 pending 强制全量比对，ver 相同也过一遍以恢复缺失类） */
    char cur[24] = {0};
    s_prefs.getString("ver", cur, sizeof(cur));
    if (!force && strcmp(cur, ver) == 0)
    {
        doc.clear();
        return true; /* 已同步：一 GET 成本/6h */
    }

    /* 3) 逐类导入（在线类固定 id 记 NVS：存在则覆盖，不存在/未记录则新建） */
    int total = 0, okN = 0;
    int catIdx = 0;
    for (JsonObject c : doc["cats"].as<JsonArray>())
    {
        if (catIdx >= RB_MAX_CATS) break;
        const char *name = c["name"] | "";
        const char *file = c["file"] | "";
        if (!name[0] || !file[0])
        {
            catIdx++;
            continue;
        }
        /* 类 id 恢复：NVS 记录的 id 仍存在 → 覆盖；否则新建回写 */
        char key[8];
        snprintf(key, sizeof(key), "cat%d", catIdx);
        int32_t id = s_prefs.getULong(key, 0);
        {
            NetCatEntry idx[8];
            int cnt = 0;
            ConfigVersion dv;
            bool exists = false;
            if (configGetNetIndex(idx, &cnt, &dv))
            {
                for (int i = 0; i < cnt; i++)
                    if (idx[i].id == id) { exists = true; break; }
            }
            if (!exists) id = -1; /* 新建（含用户删过在线类的场景） */
        }
        int newId = -1;
        if (syncOneCat(base, file, name, (int)id, &newId))
        {
            s_prefs.putULong(key, (uint32_t)newId);
            okN++;
            /* count 汇总 */
        }
        catIdx++;
    }
    doc.clear();

    /* 4) 记 ver/台数（任一类成功才算推进；全部失败下轮重试，P1-6 死循环防御=失败不动 ver） */
    if (okN > 0)
    {
        s_prefs.putString("ver", ver);
    s_prefs.putString("src", base); /* 源指纹（附录 P v3） */
        /* 台数从目录索引汇（在线类 id 集合） */
        int cnt = 0;
        NetCatEntry idx[8];
        ConfigVersion dv;
        uint32_t sum = 0;
        if (configGetNetIndex(idx, &cnt, &dv))
        {
            for (int i = 0; i < cnt; i++)
            {
                for (int k = 0; k < catIdx; k++)
                {
                    char key[8];
                    snprintf(key, sizeof(key), "cat%d", k);
                    if ((int32_t)idx[i].id == (int32_t)s_prefs.getULong(key, 0))
                        sum += (uint32_t)idx[i].count;
                }
            }
        }
        s_prefs.putULong("cnt", sum);
        netradio_catalog_reload();
        rbSlotCacheInvalidate(); /* 2.23.90 类位写入后缓存失效 */
        s_lastOk = true;
        LOG_PRINTF("[rbsync] ver=%s cats=%d/%d\n", ver, okN, catIdx);
    }
    else
    {
        s_lastOk = false;
        LOG_PRINTLN("[rbsync] all cats failed, ver not advanced");
        return false;
    }
    return true;
}

#endif /* ARDUINO */
