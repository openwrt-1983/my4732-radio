/**
 * @file ConfigStore.cpp
 * @brief 设备配置存储实现（docs/设备配置门户方案.md §3 v10；LittleFS + NVS 元数据）
 *
 * 事务模型（十轮复审定稿落地要点）：
 *  - 全局提交互斥一把锁；**读操作同样持锁**（互斥强于"读者计数"方案——回收与读天然互斥；
 *    锁内流式读为 ms 级，门户写为人速，无争用风险），版本快照仍供调用方做缓存失效比对。
 *  - 网收目录：manifest 双槽（mA/mB：schemaVer/epoch/gen/crc/cats[id,name,file,len,crc]），
 *    数据文件 e<ep>_g<gen>_cat<id>.json 按代不可变。提交="新代文件落盘→切槽→发布→回收"；
 *    回收=删"两有效槽均不引用"的 e*_g*_cat*.json（读持锁故无读者窗口；未提交文件属
 *    本事务、持锁期间不可能被回收路径触及——七轮 P0-3）。
 *  - epoch 分配（七/八/九轮 P0）：写前预留（NVS epochResv commit+读回，失败 503 中止）+
 *    **文件名扫描纳入 max 且先于任何清理**（单点记录损坏由扫描兜底）+uint32 中间值防回绕；
 *    彻底无可信元数据 → 安全基 128。
 *  - 传统预置：/cfg/radio/bandN.json 单文件域；单槽粒度写（锁内读磁盘最新改单槽）+
 *    整表 rev CAS；五步事务（tmp→close 校验→.bak→rename）。
 *  - format 无自动分支（九轮 P1-2）：挂载失败/双废 → 只读态，门户显式"初始化存储"授权。
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include <Arduino.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <esp_random.h>
#include <freertos/semphr.h>
#include <stdlib.h>

#include "ConfigStore.h"
#include "ConfigValidate.h"
#include "ConfigScan.h"
#include "ConfigTxtParse.h" /* 文本导入解析器 */
#include "../Radio/StationNames.h" /* 内置台名查名表（导出兜底=配置中心可见化，附录 T） */

#define CSTAG "[cfg] "
#define CFG_META_NS "cfgmeta"

/* ===== 状态（全部受 s_mu；读写同锁——回收与读天然互斥） ===== */
static SemaphoreHandle_t s_mu = NULL;
/* 频率别名域（定义前置：configStoreInit 写 s_aliasSession；实现见 fmnames 段后） */
static uint32_t s_aliasRevHw = 0;
static uint32_t s_aliasSession = 0;
static struct CtxFmName *s_aliasWork = nullptr;
static bool s_mounted = false;
static bool s_readonly = false;
static int s_slot = -1;              /* 当前 manifest 槽（0=A 1=B） */
static ConfigVersion s_ver = {0, 0};
static const ConfigNetSource *s_netSrc = NULL;

struct CatMeta
{
    uint16_t id;
    char name[CFG_NAME_MAX + 1];
    char file[56];
    uint32_t len;
    uint32_t crc;
};
/* 批3-A #5：s_cats+s_catsSnap BSS→PSRAM 单块（2×CFG_CAT_MAX×sizeof(CatMeta)=1856B；
 * configStoreInit 分配，s_mu 锁内访问；失败置 readonly=目录域整体不可用（写路径
 * reseed/add/import 早退、读路径 s_catN=0 空表），防 reseedCatPush NULL 写——互审 P1-7） */
static CatMeta *s_cats = NULL;
static CatMeta *s_catsSnap = NULL; /* 持锁快照（同一块的后半段） */
static int s_catN = 0;
static bool s_catMemDead = false; /* 批3-A #5：分配失败闩锁（一次性，不重试） */

/* FS 路径一律挂载点相对（core3 VFS 会自动拼 "/cfg" 前缀；2026-09-29 修复：
 * 原带 "/cfg" 前缀的路径在真机落成 "/cfg/cfg/..."，存储层整体不可用） */
static const char *NET_DIR = "/net";
static const char *SLOT_NAME[2] = {"/net/mA.json", "/net/mB.json"};
static Preferences s_meta;

/* ===== 结果 ===== */
static ConfigResult resOk()
{
    ConfigResult r = {true, CFG_OK, ""};
    return r;
}
static ConfigResult resErr(uint16_t code, const char *fmt, ...)
{
    ConfigResult r;
    r.ok = false;
    r.code = code;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(r.err, sizeof(r.err), fmt, ap);
    va_end(ap);
    return r;
}

/* ===== NVS 元数据（值 u16 + CRC8；commit+读回） ===== */
static bool metaPutU16(const char *key, uint16_t v)
{
    uint8_t rec[3] = {(uint8_t)(v & 0xFF), (uint8_t)(v >> 8), configCrc8((const uint8_t *)&v, 2)};
    if (!s_meta.putBytes(key, rec, 3))
        return false;
    uint8_t rb[3] = {0};
    if (s_meta.getBytes(key, rb, 3) != 3 || memcmp(rb, rec, 3) != 0)
        return false;
    return true;
}
static bool metaGetU16(const char *key, uint16_t *v)
{
    uint8_t rb[3] = {0};
    if (s_meta.getBytesLength(key) != 3 || s_meta.getBytes(key, rb, 3) != 3)
        return false;
    uint16_t v2 = (uint16_t)(rb[0] | (rb[1] << 8));
    if (configCrc8((const uint8_t *)&v2, 2) != rb[2])
        return false;
    *v = v2;
    return true;
}

/* ===== 路径/名字 ===== */
static void catFilePath(char *out, size_t cap, uint16_t ep, uint32_t gen, uint16_t id)
{
    snprintf(out, cap, "/net/e%u_g%lu_cat%u.json", (unsigned)ep, (unsigned long)gen, (unsigned)id);
}
static void bandFilePath(char *out, size_t cap, uint8_t band)
{
    snprintf(out, cap, "/radio/band%u.json", (unsigned)band);
}

/* ===== 带自 crc 的单文件写（manifest/band 通用；五步事务） =====
 * build 回调产出占位内容并记录 crc 数字偏移；随后回填 crc；写 tmp→校验→.bak→rename。 */
typedef long (*BuildFn)(char *buf, size_t cap, void *user, size_t *crcOff);

/* 文件自 CRC 校验（写事务判断主/备是否可信；buf 由调用方提供，长度 cap）。
 * 只认“存在 + 非空 + ≤cap + CRC 令牌一致”，打不开/超长/坏 CRC 一律不可信。 */
static bool fileCrcOk(const char *path, char *buf, size_t cap)
{
    if (!LittleFS.exists(path))
        return false;
    File f = LittleFS.open(path, "r");
    if (!f)
        return false;
    size_t len = f.size();
    if (len == 0 || len >= cap)
    {
        f.close();
        return false;
    }
    size_t got = f.read((uint8_t *)buf, len);
    f.close();
    if (got != len)
        return false;
    buf[got] = 0;
    uint32_t stored = 0;
    return cfgVerifyCrcField(buf, got, &stored) == 0;
}

static ConfigResult writeAtomic(const char *finalPath, BuildFn build, void *user, size_t cap)
{
    char tmp[80], bak[80];
    snprintf(tmp, sizeof(tmp), "%s_t%u.tmp", finalPath, (unsigned)(xTaskGetTickCount() & 0xFFFFu));
    snprintf(bak, sizeof(bak), "%s.bak", finalPath);

    /* v2.5 内部 RAM 回收（2026-09-30）：文件中转缓冲下放 PSRAM（懒分配）。原内部
     * .bss 静态缓冲合计 ~49KB——WiFi 关联期 esp_timer_create NO_MEM 黑屏元凶。
     * 批2 扩门 4096→CFG_BAND_JSON_CAP；别名域用 CFG_ALIAS_JSON_CAP（12KB），
     * 这里统一按最大域分配，cap 由调用方限定实际 builder 上限。 */
    static char* buf = nullptr;
    if (!buf) buf = (char*)heap_caps_malloc(CFG_ALIAS_JSON_CAP, MALLOC_CAP_SPIRAM);
    if (!buf) return resErr(CFG_E_IO, "psram oom");
    size_t crcOff = 0;
    long n = build(buf, cap, user, &crcOff);
    if (n < 0 || (size_t)n >= cap)
        return resErr(CFG_E_TOOLARGE, "build over limit");

    /* 回填 crc（占位形式 crc → 等宽数字；校验端同法置零重算） */
    uint32_t crc = configCrc32((const uint8_t *)buf, (size_t)n);
    char digits[CFG_MANIFEST_CRC_DIGITS + 1];
    snprintf(digits, sizeof(digits), "%010lu", (unsigned long)crc);
    for (int i = 0; i < CFG_MANIFEST_CRC_DIGITS; i++)
        buf[crcOff + (size_t)i] = digits[i];

    File f = LittleFS.open(tmp, "w");
    if (!f)
        return resErr(CFG_E_IO, "open tmp fail");
    size_t w = f.write((const uint8_t *)buf, (size_t)n);
    f.close(); /* littlefs close 即提交该文件元数据 */
    if (w != (size_t)n)
    {
        LittleFS.remove(tmp);
        return resErr(CFG_E_IO, "write short");
    }
    /* 重开校验：长度 + 自 crc */
    File chk = LittleFS.open(tmp, "r");
    if (!chk || chk.size() != (size_t)n)
    {
        if (chk)
            chk.close();
        LittleFS.remove(tmp);
        return resErr(CFG_E_IO, "tmp size verify fail");
    }
    static char* vbuf = nullptr; /* PSRAM 下放（同上）；按最大域分配 */
    if (!vbuf) vbuf = (char*)heap_caps_malloc(CFG_ALIAS_JSON_CAP, MALLOC_CAP_SPIRAM);
    if (!vbuf) { chk.close(); LittleFS.remove(tmp); return resErr(CFG_E_IO, "psram oom"); }
    size_t got = chk.read((uint8_t *)vbuf, cap - 1);
    chk.close();
    vbuf[got] = 0;
    uint32_t stored = 0;
    if (got != (size_t)n || cfgVerifyCrcField(vbuf, got, &stored) != 0 || stored != crc)
    {
        LittleFS.remove(tmp);
        return resErr(CFG_E_IO, "tmp crc verify fail");
    }
    /* 写事务按主/备可信度分流（2026-11-20 互审）：
     * 主有效→正常轮换（主升备，tmp升主）；主坏/缺失→保留有效 .bak，不再把坏主
     * 晋升为备份；主/备都坏由调用方决定是否允许（别名域在 mutate 前置拒绝，
     * manifest A/B 域的可信副本可能在另一个槽，不能在这里一刀切拒绝）。 */
    bool finalExists = LittleFS.exists(finalPath);
    bool finalOk = finalExists && fileCrcOk(finalPath, vbuf, cap);
    bool bakExists = LittleFS.exists(bak);
    bool bakOk = bakExists && fileCrcOk(bak, vbuf, cap);

    if (finalOk)
    {
        if (bakExists && !LittleFS.remove(bak))
        {
            LittleFS.remove(tmp);
            return resErr(CFG_E_IO, "bak remove fail");
        }
        if (!LittleFS.rename(finalPath, bak))
        {
            LittleFS.remove(tmp);
            return resErr(CFG_E_IO, "bak rename fail");
        }
        if (!LittleFS.rename(tmp, finalPath))
        {
            /* 第二段 rename 失败：主文件已被挪到 .bak，若不回滚会留下“主文件缺失”
             * → 读取侧看到空表（2026-11-20 VHF 丢失形态）。尽力回滚旧文件。 */
            if (!LittleFS.rename(bak, finalPath))
                LOG_PRINTLN(CSTAG "band write rollback bak->final FAIL");
            LittleFS.remove(tmp);
            return resErr(CFG_E_IO, "final rename fail");
        }
        return resOk();
    }

    /* 主坏/缺失：绝不动有效 .bak；坏主先挪 .bad（不覆盖备份），再 tmp 升主。 */
    if (finalExists)
    {
        char bad[96];
        snprintf(bad, sizeof(bad), "%s.bad", finalPath);
        if (LittleFS.exists(bad))
            LittleFS.remove(bad);
        if (!LittleFS.rename(finalPath, bad))
        {
            LittleFS.remove(tmp);
            return resErr(CFG_E_IO, "bad final rename fail");
        }
    }
    if (!LittleFS.rename(tmp, finalPath))
    {
        LittleFS.remove(tmp);
        return resErr(CFG_E_IO, "final rename fail(no trusted final)");
    }
    if (bakOk)
        LOG_PRINTF(CSTAG "write %s recovered from .bak (preserved)\n", finalPath);
    return resOk();
}

/* File 输出适配（持锁串行复用） */
static int catFilePut(void *ctx, const char *b, size_t n)
{
    File *fp = (File *)ctx;
    return (fp->write((const uint8_t *)b, n) == n) ? 0 : -1;
}

/* ===== 流式读分类站点 ===== */
static bool readCatStations(const char *path, NetStationRec *out, int cap, int *n, int startIdx)
{
    /* §7.31 P0：悬崖底 fopen=newlib __sfp lock malloc NO_MEM→abort（真机实锤：
     * 收藏页 favValidateTick 目录扫描与网收 extmem 装载窗交错，fav→网收跳转
     * 必崩）。<1024 一律软失败（对齐 rcCurUrl 悬崖线：播放态 largest 常态
     * ~1.1K，门不得高于它；abort 线 ~200B 有 5× 余量）——调用方语义已兼容：
     * 收藏校验「读失败不判死跳过」、解析链报目录不可用重试。定时器路径另在
     * favValidateTick 加 8K 宽门（纯后台美化，低水位整体让位关死交错窗）。 */
    if (heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) < 1024)
        return false;
    File f = LittleFS.open(path, "r");
    if (!f)
        return false;
    ConfigScan sc;
    cfgScanInit(&sc, CFG_SCAN_PAGE, startIdx, cap, 0, 0, out, n);
    uint8_t chunk[256];
    bool ok = true;
    while (f.available())
    {
        int r = f.read(chunk, sizeof(chunk));
        if (r <= 0)
            break;
        if (cfgScanFeed(&sc, (const char *)chunk, (size_t)r) != 0)
        {
            ok = false;
            break;
        }
    }
    f.close();
    return ok && !sc.res.err;
}

/* 读单类全部台（堆缓冲，调用方持锁负责 free） */
static bool readCatAll(const char *path, int cap, NetStationRec **out, int *n)
{
    *out = (NetStationRec *)malloc(sizeof(NetStationRec) * cap);
    if (!*out)
        return false;
    bool ok = readCatStations(path, *out, cap, n, 0);
    if (!ok)
    {
        free(*out);
        *out = NULL;
    }
    return ok;
}

/* ===== manifest 槽解析（含引用完整性深度校验） ===== */
struct SlotInfo
{
    bool valid;
    uint16_t epoch;
    uint32_t gen;
    CatMeta cats[CFG_CAT_MAX];
    int n;
};

static bool loadSlot(int idx, SlotInfo *si)
{
    memset(si, 0, sizeof(*si));
    if (!LittleFS.exists(SLOT_NAME[idx]))
        return false;
    File f = LittleFS.open(SLOT_NAME[idx], "r");
    if (!f)
        return false;
    size_t len = f.size();
    if (len == 0 || len > 2048)
    {
        f.close();
        return false;
    }
    static char* raw = nullptr; /* PSRAM 下放（同上） */
    if (!raw) raw = (char*)heap_caps_malloc(2048, MALLOC_CAP_SPIRAM);
    if (!raw) { f.close(); return false; }
    size_t got = f.read((uint8_t *)raw, 2047);
    f.close();
    raw[got] = 0;
    uint32_t stored = 0;
    if (cfgVerifyCrcField(raw, got, &stored) != 0)
        return false;

    JsonDocument doc;
    if (deserializeJson(doc, raw, got) != DeserializationError::Ok)
        return false;
    if ((int)(doc["schemaVer"] | -1) != CFG_SCHEMA_VER)
        return false;
    long ep = (long)(doc["epoch"] | -1);
    long gn = (long)(doc["gen"] | -1);
    if (ep < 1 || gn < 1)
        return false;
    si->epoch = (uint16_t)ep;
    si->gen = (uint32_t)gn;
    JsonArray arr = doc["cats"].as<JsonArray>();
    if (arr.isNull())
        return false;
    int i = 0;
    for (JsonObject o : arr)
    {
        if (i >= CFG_CAT_MAX)
            return false;
        si->cats[i].id = (uint16_t)(o["id"] | 0);
        snprintf(si->cats[i].name, sizeof(si->cats[i].name), "%s", (const char *)(o["name"] | ""));
        snprintf(si->cats[i].file, sizeof(si->cats[i].file), "%s", (const char *)(o["file"] | ""));
        /* 2026-09-29 真机：len/crc 是 uint32 值，`| 0` 以 int32 承接，crc>2^31 时
         * ArduinoJson 溢出归 0 → loadSlot 永败（每次开机误判 manifest 无效）。
         * 显式 as<uint32_t> 解析 */
        si->cats[i].len = o["len"].as<uint32_t>();
        si->cats[i].crc = o["crc"].as<uint32_t>();
        if (si->cats[i].id == 0 || !cfgValidName(si->cats[i].name, CFG_NAME_MAX) ||
            si->cats[i].file[0] == 0)
            return false;
        /* 引用完整性：存在+长度+内容 CRC（四轮 P1-1） */
        if (!LittleFS.exists(si->cats[i].file))
            return false;
        File cf = LittleFS.open(si->cats[i].file, "r");
        if (!cf)
            return false;
        size_t clen = cf.size();
        if (clen != si->cats[i].len || clen == 0 || clen > CFG_CAT_BYTES_MAX)
        {
            cf.close();
            return false;
        }
        static char* cbuf = nullptr; /* PSRAM 下放（同上）；32K 内部 .bss 曾是 NO_MEM 元凶 */
        if (!cbuf) cbuf = (char*)heap_caps_malloc(CFG_CAT_BYTES_MAX, MALLOC_CAP_SPIRAM);
        if (!cbuf) { cf.close(); return false; }
        size_t cr = cf.read((uint8_t *)cbuf, clen);
        cf.close();
        /* CRC 约定与写路径一致（2026-09-29 真机修复）：cat 文件内嵌 "crc" 字段，
         * 其值=整文件内容（crc 字段置零）的 CRC32；cfgVerifyCrcField 验自洽并取出
         * 存储值，再与 manifest 记录比对。原裸算全文 CRC 永不匹配（首启即装载失败） */
        /* cat 文件无内嵌 crc 字段：crc=整文件裸 CRC（rewriteCat 写侧同约定）。
         * 2026-09-29：原先"永失败"的真凶是上面 manifest 解析的 int32 溢出归 0 */
        if (cr != clen || configCrc32((const uint8_t *)cbuf, clen) != si->cats[i].crc)
            return false;
        i++;
    }
    si->n = i;
    si->valid = (i > 0);
    return si->valid;
}

/* ===== epoch 分配（写前预留 + 文件名扫描；七/八/九轮 P0） ===== */
static ConfigResult allocEpoch(uint16_t *out)
{
    /* 文件名扫描（先于任何清理；扫描失败=中止） */
    uint32_t scanMax = 0;
    File dir = LittleFS.open(NET_DIR);
    if (!dir)
    { /* 新格式化文件系统无此目录（自愈 reseed 首跑路径）：建目录后重开 */
        if (!LittleFS.mkdir(NET_DIR))
            return resErr(CFG_E_READONLY, "net dir open fail");
        dir = LittleFS.open(NET_DIR);
        if (!dir)
            return resErr(CFG_E_READONLY, "net dir open fail");
    }
    File ent;
    while ((ent = dir.openNextFile()))
    {
        String fn = String(ent.path());
        ent.close();
        const char *base = fn.c_str();
        const char *slash = strrchr(base, '/');
        if (slash)
            base = slash + 1;
        uint16_t ep, id;
        uint32_t gen;
        bool isData = cfgParseCatFileName(base, &ep, &gen, &id);
        if (isData)
        {
            if ((uint32_t)ep > scanMax)
                scanMax = ep;
        }
        /* 未知/歧义 .json 不静默跳过（tmp/bak/manifest 除外）——十轮约束 */
        size_t L = strlen(base);
        String baseS = String(base);
        bool known = isData || baseS == "mA.json" || baseS == "mB.json" ||
                     baseS.endsWith(".tmp") || baseS.endsWith(".bak");
        if (!known && L > 5 && strcmp(base + L - 5, ".json") == 0)
        {
            dir.close();
            return resErr(CFG_E_READONLY, "unknown file in net dir");
        }
    }
    dir.close();
    uint16_t last = 0, resv = 0;
    bool hasLast = metaGetU16("epLast", &last);
    bool hasResv = metaGetU16("epResv", &resv);
    uint32_t m = scanMax;
    if (hasLast && (uint32_t)last > m)
        m = last;
    if (hasResv && (uint32_t)resv > m)
        m = resv;
    if (s_slot >= 0 && (uint32_t)s_ver.epoch > m)
        m = s_ver.epoch;
    uint32_t E = m + 1; /* uint32 中间值防回绕（八轮 P2-1） */
    if (E > CFG_EPOCH_MAX)
        return resErr(CFG_E_INVALID, "epoch exhausted");
    /* 写前预留：commit+读回，失败 503 中止（绝不创建文件） */
    if (!metaPutU16("epResv", (uint16_t)E))
        return resErr(CFG_E_READONLY, "reserve nvs fail");
    *out = (uint16_t)E;
    return resOk();
}

/* ===== 提交 manifest（新代元数据 → 非当前槽 → 发布 → 回收） ===== */
/* manifest 构建回调（writeAtomic 用；cats 取持锁快照） */
struct ManifestBuildCtx
{
    uint16_t epoch;
    uint32_t gen;
};
#define s_catsSnap (s_cats + CFG_CAT_MAX) /* 批3-A #5：单块后半段（宏保持引用点零改动；
                                            * 表达式退化为指针算术，禁 sizeof(数组)——
                                            * :425 memcpy 用 sizeof(CatMeta)*s_catN 已合规） */
static int s_catsSnapN = 0;
static long buildManifestCb(char *buf, size_t cap, void *user, size_t *crcOff)
{
    ManifestBuildCtx *c = (ManifestBuildCtx *)user;
    ConfigManifestCat cm[CFG_CAT_MAX];
    for (int i = 0; i < s_catsSnapN; i++)
        cm[i] = {s_catsSnap[i].id, s_catsSnap[i].name, s_catsSnap[i].file, s_catsSnap[i].len, s_catsSnap[i].crc};
    return cfgBuildManifest(buf, cap, c->epoch, c->gen, cm, s_catsSnapN, crcOff);
}

static ConfigResult commitManifest(uint16_t epoch, uint32_t gen)
{
    static ManifestBuildCtx ctx;
    ctx.epoch = epoch;
    ctx.gen = gen;
    memcpy(s_catsSnap, s_cats, sizeof(CatMeta) * s_catN);
    s_catsSnapN = s_catN;

    int other = 1 - s_slot;
    if (s_slot < 0)
        other = 0; /* 首个 manifest 写 A 槽 */
    ConfigResult r = writeAtomic(SLOT_NAME[other], buildManifestCb, &ctx, CFG_BAND_JSON_CAP);
    if (!r.ok)
        return r;
    s_slot = other;
    s_ver.epoch = epoch;
    s_ver.gen = gen;
    /* 发布后回写 lastEpoch（落后无害：分配器取多源 max） */
    (void)metaPutU16("epLast", epoch);
    return resOk();
}

/* ===== 回收：两有效槽均不引用的代文件（读持锁故无读者窗口；七轮 P0-3） ===== */
static void reclaimNow()
{
    /* 批3-A #3：死变量 ref[40][56] 删除（(void)ref 纯死代码，互审 P2-1 map 实证 0B 落栈，
     * 但栈峰值声明 2.2KB 有误导性，删） */
    /* 简化实现：遍历 /cfg/net，凡 e*_g*_cat*.json 不在当前 manifest 引用集中即删
     * （另一槽是上一代 manifest——其引用文件若仍需要，属于上一代：读持锁无在途读者，
     *  且上一代 manifest 自身仍是"有效槽"——保守起见对另一槽也解析引用集） */
    SlotInfo other;
    bool hasOther = s_slot >= 0 && loadSlot(1 - s_slot, &other);
    File dir = LittleFS.open(NET_DIR);
    if (!dir)
        return;
    File ent;
    while ((ent = dir.openNextFile()))
    {
        String fn = String(ent.path());
        ent.close();
        const char *slash = strrchr(fn.c_str(), '/');
        String base = slash ? String(slash + 1) : fn;
        uint16_t ep, id;
        uint32_t gen;
        if (!cfgParseCatFileName(base.c_str(), &ep, &gen, &id))
            continue; /* tmp/bak/manifest 非数据文件，不动 */
        bool referenced = false;
        for (int i = 0; i < s_catN; i++)
            if (fn == s_cats[i].file)
                referenced = true;
        if (!referenced && hasOther)
            for (int i = 0; i < other.n; i++)
                if (fn == other.cats[i].file)
                    referenced = true;
        if (!referenced)
        {
            char full[80];
            snprintf(full, sizeof(full), "%s/%s", NET_DIR, base.c_str());
            LittleFS.remove(full);
        }
    }
    dir.close();
}

/* ===== 分类元数据查找 ===== */
static CatMeta *findCat(uint16_t catId)
{
    for (int i = 0; i < s_catN; i++)
        if (s_cats[i].id == catId)
            return &s_cats[i];
    return NULL;
}
static uint16_t maxIdInCatFile(const char *file)
{
    NetStationRec *all = NULL;
    int n = 0;
    uint16_t mx = 0;
    if (readCatAll(file, CFG_STN_MAX, &all, &n))
    {
        for (int i = 0; i < n; i++)
            if (all[i].id > mx)
                mx = all[i].id;
        free(all);
    }
    return mx;
}

/* ===== 单类整文件重写（读-改-写的公共尾：新代文件+manifest 提交） ===== */
static ConfigResult rewriteCat(const CatMeta *meta, const NetStationRec *st, int n, bool bumpGen)
{
    /* 序列化字节双限在 cfgWriteCatJson 内强制 */
    uint32_t newGen = (uint32_t)(s_ver.gen + 1);
    if (newGen == 0 || newGen > 4294967294u)
        return resErr(CFG_E_INVALID, "gen exhausted");

    char newPath[64];
    catFilePath(newPath, sizeof(newPath), s_ver.epoch, newGen, meta->id);
    /* 流式写新代文件（自 crc 存 manifest） */
    File f = LittleFS.open((String(newPath) + "_t.tmp").c_str(), "w");
    if (!f)
        return resErr(CFG_E_IO, "open new cat fail");
    ConfigOut o = {catFilePut, &f};
    long len = cfgWriteCatJson(&o, meta->id, st, n);
    f.close();
    if (len < 0)
    {
        LittleFS.remove((String(newPath) + "_t.tmp").c_str());
        return resErr(CFG_E_TOOLARGE, "cat over limit");
    }
    String tmpPath = String(newPath) + "_t.tmp";
    /* 重开校验长度+crc */
    File chk = LittleFS.open(tmpPath.c_str(), "r");
    if (!chk || chk.size() != (size_t)len)
    {
        if (chk)
            chk.close();
        LittleFS.remove(tmpPath.c_str());
        return resErr(CFG_E_IO, "cat tmp verify");
    }
    char *vbuf = (char *)malloc((size_t)len + 1);
    if (!vbuf)
    {
        LittleFS.remove(tmpPath.c_str());
        return resErr(CFG_E_IO, "oom");
    }
    size_t got = chk.read((uint8_t *)vbuf, (size_t)len);
    chk.close();
    uint32_t crc = configCrc32((const uint8_t *)vbuf, got);
    free(vbuf);
    if (!LittleFS.rename(tmpPath.c_str(), newPath))
    {
        LittleFS.remove(tmpPath.c_str());
        return resErr(CFG_E_IO, "cat rename fail");
    }
    /* 更新元数据并提交 manifest（gen+1） */
    CatMeta nm = *meta;
    snprintf(nm.file, sizeof(nm.file), "%s", newPath);
    nm.len = (uint32_t)len;
    nm.crc = crc;
    for (int i = 0; i < s_catN; i++)
        if (s_cats[i].id == nm.id)
            s_cats[i] = nm;
    (void)bumpGen;
    ConfigResult r = commitManifest(s_ver.epoch, newGen);
    if (!r.ok)
        return r;
    reclaimNow();
    return resOk();
}

/* ===== 校验入参 ===== */
static bool validStation(const NetStationRec *s)
{
    return cfgValidName(s->name, CFG_NAME_MAX) &&
           cfgValidUrl(s->url, CFG_URL_MAX) && cfgValidStatus(s->status);
}

/* =====================================================================
 *  公开 API
 * ===================================================================== */

void configStoreInit(void)
{
    if (s_mu)
        return;
    s_mu = xSemaphoreCreateMutex();
    xSemaphoreTake(s_mu, portMAX_DELAY);
    /* 频率别名“已应用”确认的会话标识：每次上电随机一次，防止重启后旧 rev 撞新 rev。
     * 0 保留给“未初始化/旧固件”，生成时避开 0。 */
    s_aliasSession = esp_random() & 0x7FFFFFFFu; /* RC JSON 用有符号 long 输出，限 31 位 */
    if (s_aliasSession == 0)
        s_aliasSession = 1;
    /* 批3-A #5：s_cats+s_catsSnap 单块 PSRAM（1856B；两级全败=目录域整体不可用：
     * 置 readonly 拦全部写路径（reseed/add/import 既有门早退）+跳过装载（s_catN=0
     * 读路径天然空表）——防 reseedCatPush/memcpy NULL 写，互审 P1-7） */
    s_cats = (CatMeta *)heap_caps_calloc(2 * CFG_CAT_MAX, sizeof(CatMeta), MALLOC_CAP_SPIRAM);
    if (!s_cats)
        s_cats = (CatMeta *)calloc(2 * CFG_CAT_MAX, sizeof(CatMeta));
    if (!s_cats)
    {
        s_catMemDead = true;
        s_readonly = true;
        xSemaphoreGive(s_mu);
        LOG_PRINTLN(CSTAG "cat table alloc FAIL → 目录域只读（濒死降级）");
        return;
    }
    /* meta NVS（epoch 预留/提交游标）：未 begin 时 putBytes 必败（2026-09-29 真机：
     * reseed 卡 "reserve nvs fail" 根因；sim 下 Preferences 为桩，真机首跑才暴露） */
    if (!s_meta.begin("cfgmeta", false))
        LOG_PRINTLN(CSTAG "meta NVS open fail（epoch 预留不可用）");

    s_mounted = LittleFS.begin(false /*先试正常挂载*/, "/cfg", 4, "spiffs");
    if (!s_mounted)
    {
        /* 自愈（2026-09-29 真机）：新设备分区从未格式化/已损坏时，原设计只进只读态，
         * 但 v2 门户页没有"初始化存储"入口（/api/sys/format 的恢复 nonce 无任何呈现
         * 路径）→ 死锁。挂载失败即显式 format 重挂；数据代价仅限本就不可挂载的内容，
         * 有效数据分区不受影响（正常挂载成功不会走到这里） */
        s_mounted = LittleFS.begin(true /*显式 format*/, "/cfg", 4, "spiffs");
        LOG_PRINTF(CSTAG "%s\n", s_mounted ? "挂载失败 → 已格式化重挂（自愈）"
                                               : "格式化重挂仍失败 → 只读恢复态");
    }
    if (!s_mounted)
    {
        s_readonly = true;
        xSemaphoreGive(s_mu);
        return;
    }

    /* 附录 K：/radio 目录自建（band/fmnames 写路径；open("w") 不自建父目录——
     * 真机首配会话 598 "open tmp fail" 根因，2026-09-29） */
    if (!LittleFS.exists("/radio"))
        LittleFS.mkdir("/radio");

    SlotInfo sa, sb;
    bool va = loadSlot(0, &sa);
    bool vb = loadSlot(1, &sb);
    SlotInfo *pick = NULL;
    if (va && vb)
    {
        if (sa.epoch == sb.epoch && sa.gen == sb.gen)
            pick = &sa;
        else
            pick = (sa.epoch > sb.epoch || (sa.epoch == sb.epoch && sa.gen > sb.gen)) ? &sa : &sb;
    }
    else if (va)
        pick = &sa;
    else if (vb)
        pick = &sb;

    if (!pick)
    {
        /* 格式化后无 manifest：保持只读标记，待数据源注册后自动 reseed（见
         * configStoreSetNetSource；本函数内 reseed 会因 s_netSrc 未注册而失败） */
        s_readonly = true;
        xSemaphoreGive(s_mu);
        LOG_PRINTLN(CSTAG "无有效 manifest → 等数据源注册后自动 reseed（自愈）");
        return;
    }
    s_slot = (pick == &sa) ? 0 : 1;
    s_ver.epoch = pick->epoch;
    s_ver.gen = pick->gen;
    s_catN = pick->n;
    memcpy(s_cats, pick->cats, sizeof(CatMeta) * s_catN);
    LOG_PRINTF(CSTAG "init: slot=%c epoch=%u gen=%lu cats=%d heap=%u\n", s_slot == 0 ? 'A' : 'B',
                  s_ver.epoch, (unsigned long)s_ver.gen, s_catN,
                  (unsigned)ESP.getFreeHeap());
    xSemaphoreGive(s_mu);
}

bool configStoreMounted(void)
{
    return s_mounted;
}
bool configStoreReadonly(void)
{
    return s_readonly;
}
ConfigVersion configNetVersion(void)
{
    xSemaphoreTake(s_mu, portMAX_DELAY);
    ConfigVersion v = s_ver;
    xSemaphoreGive(s_mu);
    return v;
}

void configStoreSetNetSource(const ConfigNetSource *src)
{
    /* 自愈 reseed（2026-09-29）：出厂源注册即触发——新设备/格式化自愈后无 manifest
     * 时自动重建内置目录并解除只读（原路径依赖门户"初始化存储"UI，页面未实现） */
    bool needReseed = false;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    s_netSrc = src;
    needReseed = (src && s_mounted && s_readonly);
    xSemaphoreGive(s_mu);
    if (needReseed)
    {
        /* 此状态语义="可写但空目录"（挂载成功、无 manifest），非"保护有效数据"：
         * 先解除只读再 reseed（写路径统一判 s_readonly），失败则回滚标记 */
        xSemaphoreTake(s_mu, portMAX_DELAY);
        s_readonly = false;
        xSemaphoreGive(s_mu);
        ConfigResult r = configNetReseed();
        LOG_PRINTF(CSTAG "auto reseed: %s%s%s\n", r.ok ? "OK" : "FAIL",
                      r.ok ? "" : " err=", r.ok ? "" : r.err);
        if (!r.ok)
        {
            xSemaphoreTake(s_mu, portMAX_DELAY);
            s_readonly = true;
            xSemaphoreGive(s_mu);
        }
    }

    xSemaphoreTake(s_mu, portMAX_DELAY);
    s_netSrc = src;
    xSemaphoreGive(s_mu);
}

/* ---- 传统预置 ---- */

/* rev 参与内容 CRC：经 ctx 传入 */
struct BandBuildCtx
{
    uint32_t rev;
    const RadioPresetSlot *slots; /* 批2：改指针——调用方缓冲在 s_mu 锁内稳定
                                   *（工作缓冲/调用方自有缓冲），免 3.4KB BSS 副本 */
};
static long buildBandCb2(char *buf, size_t cap, void *user, size_t *crcOff)
{
    BandBuildCtx *c = (BandBuildCtx *)user;
    long n = cfgBuildBandJson(buf, cap, c->rev, c->slots, CFG_SLOTS, crcOff);
    if (n > CFG_BAND_JSON_CAP - 8) /* band 域写门（批2 扩门：60 槽最坏体 6.96KB；附录 K
                                    * 余量纪律写门<CAP-8，消除「恰写入读不回」） */
        return -1;
    return n;
}

/* 批2：CFG_SLOTS 波段工作缓冲（s_mu 锁内串行使用；BSS→PSRAM 堆，calloc 零初始化
 * 互审 B-P0-1；PSRAM 满回退内部，两级全败返 NULL 由调用方走 IO 错误） */
static RadioPresetSlot *s_bandWork = NULL;
static RadioPresetSlot *bandWorkLocked(void)
{
    if (s_bandWork)
        return s_bandWork;
    s_bandWork = (RadioPresetSlot *)heap_caps_calloc(CFG_SLOTS, sizeof(RadioPresetSlot),
                                                     MALLOC_CAP_SPIRAM);
    if (!s_bandWork)
        s_bandWork = (RadioPresetSlot *)calloc(CFG_SLOTS, sizeof(RadioPresetSlot));
    return s_bandWork;
}

/* 锁内直读波段文件（公开 get 的内核；不可对 s_mu 重入） */
static bool readBandFileLocked(const char *path, RadioPresetSlot out[CFG_SLOTS],
                               uint32_t *rev, bool *exists)
{
    *exists = LittleFS.exists(path);
    bool ok = false;
    if (*exists)
    {
        File f = LittleFS.open(path, "r");
        if (f)
        {
            size_t len = f.size();
            static char* raw = nullptr; /* PSRAM 下放（同上）；批2 扩门 2048→CFG_BAND_JSON_CAP */
            if (!raw) raw = (char*)heap_caps_malloc(CFG_BAND_JSON_CAP, MALLOC_CAP_SPIRAM);
            if (len > 0 && len <= CFG_BAND_JSON_CAP && raw)
            {
                size_t got = f.read((uint8_t *)raw, CFG_BAND_JSON_CAP - 1);
                raw[got] = 0;
                uint32_t stored = 0;
                JsonDocument doc;
                if (cfgVerifyCrcField(raw, got, &stored) == 0 &&
                    deserializeJson(doc, raw, got) == DeserializationError::Ok &&
                    (int)(doc["schemaVer"] | -1) == CFG_SCHEMA_VER)
                {
                    if (rev)
                        *rev = (uint32_t)(doc["rev"] | 0);
                    JsonArray arr = doc["slots"].as<JsonArray>();
                    int i = 0;
                    ok = true;
                    for (JsonObject o : arr)
                    {
                        if (i >= CFG_SLOTS)
                            break;
                        out[i].freqKhz = (uint32_t)(o["f"] | 0);
                        snprintf(out[i].name, sizeof(out[i].name), "%s", (const char *)(o["n"] | ""));
                        i++;
                    }
                    for (; i < CFG_SLOTS; i++)
                    {
                        out[i].freqKhz = 0;
                        out[i].name[0] = 0;
                    }
                }
            }
            f.close();
        }
    }
    return ok;
}

/* 主文件读取；主文件缺失/损坏时回退 .bak（ConfigStore 五步写留下的上一版）。
 * 注意：主文件是**合法空表**时视为用户有意清空，不回退 .bak。 */
static bool readBandLocked(uint8_t band, RadioPresetSlot out[CFG_SLOTS], uint32_t *rev)
{
    char path[48], bak[56];
    bandFilePath(path, sizeof(path), band);
    snprintf(bak, sizeof(bak), "%s.bak", path);
    bool ex = false;
    if (readBandFileLocked(path, out, rev, &ex))
        return true;
    bool bex = false;
    uint32_t brev = 0;
    if (readBandFileLocked(bak, out, &brev, &bex))
    {
        if (rev)
            *rev = brev;
        LOG_PRINTF("[cfg] band%u read fallback bak rev=%lu (final exists=%d)\n",
                   band, (unsigned long)brev, (int)ex);
        return true;
    }
    if (rev)
        *rev = 0;
    return false;
}

static ConfigResult writeBandLocked(uint8_t band, const RadioPresetSlot slots[CFG_SLOTS], uint32_t newRev)
{
    static BandBuildCtx bc; /* 持锁串行；bc.slots=调用方缓冲指针（s_mu 锁内稳定，批2 免副本） */
    bc.rev = newRev;
    bc.slots = slots;
    char path[48];
    bandFilePath(path, sizeof(path), band);
    int n = 0; /* 写审计：谁在何时把某段写成空表，日志可追（VHF 17→0 复盘用） */
    for (int i = 0; i < CFG_SLOTS; i++)
        if (slots[i].freqKhz != 0) n++;
    LOG_PRINTF("[cfg] band write b=%u rev=%lu n=%d\n", band, (unsigned long)newRev, n);
    return writeAtomic(path, buildBandCb2, &bc, CFG_BAND_JSON_CAP);
}

bool configGetRadioBand(uint8_t band, RadioPresetSlot out[CFG_SLOTS], uint32_t *rev)
{
    bool exists = false, broken = false;
    return configGetRadioBandEx(band, out, rev, &exists, &broken);
}

bool configGetRadioBandEx(uint8_t band, RadioPresetSlot out[CFG_SLOTS], uint32_t *rev,
                          bool *exists, bool *broken)
{
    if (band >= CFG_BAND_MAX || !out || !exists || !broken)
        return false;
    char path[48];
    bandFilePath(path, sizeof(path), band);
    xSemaphoreTake(s_mu, portMAX_DELAY);
    *exists = LittleFS.exists(path);
    *broken = false;
    bool ok = readBandLocked(band, out, rev);
    xSemaphoreGive(s_mu);
    if (*exists && !ok)
        *broken = true; /* 有文件但 >2048/CRC/schema 坏——门户提示覆盖风险，不静默当空表 */
    if (!ok && rev)
        *rev = 0;
    return ok;
}

/* 设备侧"全部删除"写穿：整表清空 + rev+1（附录 K：RAM/NVS 清而 FS 不清 = 门户幽灵台） */
ConfigResult configClearRadioBand(uint8_t band)
{
    if (band >= CFG_BAND_MAX)
        return resErr(CFG_E_PARAM, "band");
    if (!s_mounted || s_readonly)
        return resErr(CFG_E_READONLY, "storage readonly");
    xSemaphoreTake(s_mu, portMAX_DELAY);
    RadioPresetSlot *w = bandWorkLocked(); /* 批2：栈数组→锁内工作缓冲（互审 C-P0-1） */
    if (!w)
    {
        xSemaphoreGive(s_mu);
        return resErr(CFG_E_IO, "work buf oom");
    }
    uint32_t rev = 0;
    readBandLocked(band, w, &rev);
    memset(w, 0, (size_t)CFG_SLOTS * sizeof(RadioPresetSlot));
    ConfigResult r = writeBandLocked(band, w, rev + 1);
    xSemaphoreGive(s_mu);
    return r;
}

/* 设备侧单槽存台：锁内以磁盘最新为基线改单槽（复审七轮 P0-1——缓存绝不做持久化真源） */
ConfigResult configSetRadioSlot(uint8_t band, uint8_t slot, uint32_t freqKhz, const char *name)
{
    if (band >= CFG_BAND_MAX || slot >= CFG_SLOTS)
        return resErr(CFG_E_PARAM, "band/slot");
    if (!s_mounted || s_readonly)
        return resErr(CFG_E_READONLY, "storage readonly");
    /* §29 F1：预置名空=未命名合法（autoscanStore 空名口径；原 cfgValidName 使搜台存台恒 422） */
    if (freqKhz != 0 && !cfgValidNameOrEmpty(name ? name : "", CFG_NAME_MAX))
        return resErr(CFG_E_INVALID, "preset name invalid");
    xSemaphoreTake(s_mu, portMAX_DELAY);
    RadioPresetSlot *cur = bandWorkLocked(); /* 批2：cur+upd 两栈数组→单工作缓冲（互审 C-P0-1：
                                              * 60 槽 2×3.3KB 必爆 radioTask 8K 栈） */
    if (!cur)
    {
        xSemaphoreGive(s_mu);
        return resErr(CFG_E_IO, "work buf oom");
    }
    uint32_t rev = 0;
    if (!readBandLocked(band, cur, &rev))
        memset(cur, 0, (size_t)CFG_SLOTS * sizeof(RadioPresetSlot)); /* 文件不存在/损坏：零基线（防栈垃圾随单槽写写盘） */
    cur[slot].freqKhz = freqKhz;
    snprintf(cur[slot].name, sizeof(cur[slot].name), "%s", name ? name : "");
    ConfigResult r = writeBandLocked(band, cur, rev + 1);
    xSemaphoreGive(s_mu);
    return r;
}

ConfigResult configSetRadioBand(uint8_t band, const RadioPresetSlot in[CFG_SLOTS], uint32_t expectedRev)
{
    if (band >= CFG_BAND_MAX || !in)
        return resErr(CFG_E_PARAM, "band");
    if (!s_mounted || s_readonly)
        return resErr(CFG_E_READONLY, "storage readonly");
    xSemaphoreTake(s_mu, portMAX_DELAY);
    RadioPresetSlot *norm = bandWorkLocked(); /* 批2：norm+cur 两栈数组→单工作缓冲
                                               *（互审 C-P0-1：60 槽 2×3.3KB，radioTask
                                               * 8K 栈必爆）；norm 语义保留（空槽名归零） */
    if (!norm)
    {
        xSemaphoreGive(s_mu);
        return resErr(CFG_E_IO, "work buf oom");
    }
    uint32_t curRev = 0;
    bool exists = readBandLocked(band, norm, &curRev); /* 先借工作缓冲读 rev（单缓冲复用：
                                                        * 读后 norm 内容作废，随即重装） */
    if (exists && curRev != expectedRev)
    {
        xSemaphoreGive(s_mu);
        return resErr(CFG_E_CONFLICT, "rev %u != %u", (unsigned)curRev, (unsigned)expectedRev);
    }
    memcpy(norm, in, (size_t)CFG_SLOTS * sizeof(RadioPresetSlot));
    for (int i = 0; i < CFG_SLOTS; i++)
    {
        if (norm[i].freqKhz == 0)
        {
            norm[i].name[0] = 0; /* f=0 槽名归零（附录 K：防残留名污染文件） */
            continue; /* 空槽 */
        }
        if (!cfgValidNameOrEmpty(norm[i].name, CFG_NAME_MAX)) /* §29 F1：空名同口径合法 */
        {
            xSemaphoreGive(s_mu);
            return resErr(CFG_E_INVALID, "slot %d name invalid", i);
        }
    }
    ConfigResult r = writeBandLocked(band, norm, exists ? curRev + 1 : 1);
    xSemaphoreGive(s_mu);
    return r;
}

bool configGetNetIndex(NetCatEntry out[CFG_CAT_MAX], int *count, ConfigVersion *ver)
{
    if (!out || !count || !ver)
        return false;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    if (s_catN == 0)
    {
        xSemaphoreGive(s_mu);
        return false;
    }
    int i = 0;
    for (; i < s_catN; i++)
    {
        out[i].id = s_cats[i].id;
        snprintf(out[i].name, sizeof(out[i].name), "%s", s_cats[i].name);
        NetStationRec *all = NULL;
        int n = 0;
        out[i].count = 0;
        if (readCatAll(s_cats[i].file, CFG_STN_MAX, &all, &n))
        {
            out[i].count = n;
            free(all);
        }
    }
    *count = s_catN;
    *ver = s_ver;
    xSemaphoreGive(s_mu);
    return true;
}

bool configGetNetStationPage(int catId, int startIdx, NetStationRec *out, int cap, int *n)
{
    if (!out || !n || catId <= 0)
        return false;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    CatMeta *m = findCat((uint16_t)catId);
    if (!m)
    {
        xSemaphoreGive(s_mu);
        return false;
    }
    bool ok = readCatStations(m->file, out, cap, n, startIdx);
    xSemaphoreGive(s_mu);
    return ok;
}

bool configGetNetStationById(int catId, int stnId, NetStationRec *out)
{
    if (!out || catId <= 0 || stnId <= 0)
        return false;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    CatMeta *m = findCat((uint16_t)catId);
    if (!m)
    {
        xSemaphoreGive(s_mu);
        return false;
    }
    NetStationRec rec;
    int n = 0;
    bool ok = readCatStations(m->file, &rec, 1, &n, 0);
    (void)rec;
    (void)n;
    /* 按 id 单台：用 ONE 模式重读 */
    ConfigScan sc;
    cfgScanInit(&sc, CFG_SCAN_ONE_ID, 0, 0, (uint16_t)stnId, 0, out, &n);
    File f = LittleFS.open(m->file, "r");
    ok = false;
    if (f)
    {
        uint8_t chunk[256];
        ok = true;
        while (f.available())
        {
            int r = f.read(chunk, sizeof(chunk));
            if (r <= 0)
                break;
            int fr = cfgScanFeed(&sc, (const char *)chunk, (size_t)r);
            if (fr != 0)
            {
                if (fr < 0)
                    ok = false;
                break;
            }
        }
        f.close();
        ok = ok && sc.res.found == 1 && !sc.res.err;
    }
    xSemaphoreGive(s_mu);
    return ok;
}

/* ---- 网收写路径公共：读全部→改→校验→重写提交 ---- */
static ConfigResult modifyCatStations(uint16_t catId, ConfigVersion base,
                                      void (*mutate)(NetStationRec *arr, int *n, void *ctx, ConfigResult *err),
                                      void *ctx)
{
    if (!s_mounted || s_readonly)
        return resErr(CFG_E_READONLY, "storage readonly");
    xSemaphoreTake(s_mu, portMAX_DELAY);
    if (base.epoch != s_ver.epoch || base.gen != s_ver.gen)
    {
        xSemaphoreGive(s_mu);
        return resErr(CFG_E_CONFLICT, "version moved");
    }
    CatMeta *m = findCat(catId);
    if (!m)
    {
        xSemaphoreGive(s_mu);
        return resErr(CFG_E_NOTFOUND, "cat not found");
    }
    NetStationRec *arr = NULL;
    int n = 0;
    if (!readCatAll(m->file, CFG_STN_MAX, &arr, &n))
    {
        xSemaphoreGive(s_mu);
        return resErr(CFG_E_IO, "cat read fail");
    }
    ConfigResult err = resOk();
    mutate(arr, &n, ctx, &err);
    if (!err.ok)
    {
        free(arr);
        xSemaphoreGive(s_mu);
        return err;
    }
    ConfigResult r = rewriteCat(m, arr, n, true);
    free(arr);
    xSemaphoreGive(s_mu);
    return r;
}

/* —— 各 mutate 回调 —— */
struct SetStnCtx
{
    int idxOrNew;
    NetStationRec in;
};
static void mutSetStn(NetStationRec *arr, int *n, void *ctx, ConfigResult *err)
{
    SetStnCtx *c = (SetStnCtx *)ctx;
    if (!validStation(&c->in))
    {
        *err = resErr(CFG_E_INVALID, "station fields invalid");
        return;
    }
    if (c->idxOrNew < 0)
    {
        if (*n >= CFG_STN_MAX)
        {
            *err = resErr(CFG_E_INVALID, "cat full(128)");
            return;
        }
        uint16_t mx = 0;
        for (int i = 0; i < *n; i++)
            if (arr[i].id > mx)
                mx = arr[i].id;
        c->in.id = (uint16_t)(mx + 1);
        arr[(*n)++] = c->in;
    }
    else
    {
        if (c->idxOrNew >= *n)
        {
            *err = resErr(CFG_E_NOTFOUND, "idx not found");
            return;
        }
        c->in.id = arr[c->idxOrNew].id; /* id 稳定不随改写漂移 */
        arr[c->idxOrNew] = c->in;
    }
}

struct DelStnCtx
{
    int idx;
};
static void mutDelStn(NetStationRec *arr, int *n, void *ctx, ConfigResult *err)
{
    DelStnCtx *c = (DelStnCtx *)ctx;
    if (c->idx >= *n)
    {
        *err = resErr(CFG_E_NOTFOUND, "idx not found");
        return;
    }
    for (int i = c->idx; i < *n - 1; i++)
        arr[i] = arr[i + 1];
    (*n)--;
}

struct MoveStnCtx
{
    int idx, dir;
};
static void mutMoveStn(NetStationRec *arr, int *n, void *ctx, ConfigResult *err)
{
    MoveStnCtx *c = (MoveStnCtx *)ctx;
    int j = c->idx + c->dir;
    if (c->idx >= *n || j < 0 || j >= *n)
    {
        *err = resErr(CFG_E_NOTFOUND, "idx not found");
        return;
    }
    NetStationRec t = arr[c->idx];
    arr[c->idx] = arr[j];
    arr[j] = t;
}

ConfigResult configSetNetStation(int catId, int idxOrNew, const NetStationRec *in, ConfigVersion base)
{
    if (!in)
        return resErr(CFG_E_PARAM, "in");
    SetStnCtx c = {idxOrNew, *in};
    return modifyCatStations((uint16_t)catId, base, mutSetStn, &c);
}
ConfigResult configDelNetStation(int catId, int idx, ConfigVersion base)
{
    DelStnCtx c = {idx};
    return modifyCatStations((uint16_t)catId, base, mutDelStn, &c);
}
ConfigResult configMoveNetStation(int catId, int idx, int dir, ConfigVersion base)
{
    MoveStnCtx c = {idx, dir};
    return modifyCatStations((uint16_t)catId, base, mutMoveStn, &c);
}

/* ---- 分类增/改名/删 ---- */
ConfigResult configAddNetCat(const char *name, int *idOut, ConfigVersion base)
{
    if (!cfgValidName(name, CFG_NAME_MAX))
        return resErr(CFG_E_INVALID, "cat name invalid");
    if (!s_mounted || s_readonly)
        return resErr(CFG_E_READONLY, "storage readonly");
    xSemaphoreTake(s_mu, portMAX_DELAY);
    if (base.epoch != s_ver.epoch || base.gen != s_ver.gen)
    {
        xSemaphoreGive(s_mu);
        return resErr(CFG_E_CONFLICT, "version moved");
    }
    if (s_catN >= CFG_CAT_MAX)
    {
        xSemaphoreGive(s_mu);
        return resErr(CFG_E_INVALID, "cats full(8)");
    }
    uint16_t newId = 1;
    for (int i = 0; i < s_catN; i++)
        if (s_cats[i].id >= newId)
            newId = (uint16_t)(s_cats[i].id + 1);
    /* 空类文件（新代） */
    CatMeta m = {};
    m.id = newId;
    snprintf(m.name, sizeof(m.name), "%s", name);
    /* 先入运行态索引再 rewriteCat（潜伏缺陷修复 2026-11-14：原实现只 rewriteCat 原位
     * 更新「已存在 id」——新类不进 s_cats → commitManifest 快照缺新类 → reclaimNow
     * 当场 GC 新类文件 + GetNetIndex 读不回。历史目录全经 reseed/TXT 导入建账所以
     * 门户/RC 的运行期 add 从未真落账（native 无 FS 域用例未覆盖）。写失败回滚防半账 */
    s_cats[s_catN++] = m;
    NetStationRec none[1];
    ConfigResult r = rewriteCat(&m, none, 0, true);
    if (!r.ok)
    {
        s_catN--;
        return r;
    }
    if (idOut)
        *idOut = newId;
    xSemaphoreGive(s_mu);
    return r;
}

ConfigResult configSetNetCatName(int catId, const char *name, ConfigVersion base)
{
    if (!cfgValidName(name, CFG_NAME_MAX))
        return resErr(CFG_E_INVALID, "cat name invalid");
    if (!s_mounted || s_readonly)
        return resErr(CFG_E_READONLY, "storage readonly");
    xSemaphoreTake(s_mu, portMAX_DELAY);
    if (base.epoch != s_ver.epoch || base.gen != s_ver.gen)
    {
        xSemaphoreGive(s_mu);
        return resErr(CFG_E_CONFLICT, "version moved");
    }
    CatMeta *m = findCat((uint16_t)catId);
    if (!m)
    {
        xSemaphoreGive(s_mu);
        return resErr(CFG_E_NOTFOUND, "cat not found");
    }
    snprintf(m->name, sizeof(m->name), "%s", name);
    ConfigResult r = commitManifest(s_ver.epoch, s_ver.gen + 1); /* 仅元数据变化：同代文件引用不变 */
    if (r.ok)
        reclaimNow();
    xSemaphoreGive(s_mu);
    return r;
}

ConfigResult configDelNetCat(int catId, bool confirm, ConfigVersion base)
{
    if (!s_mounted || s_readonly)
        return resErr(CFG_E_READONLY, "storage readonly");
    xSemaphoreTake(s_mu, portMAX_DELAY);
    if (base.epoch != s_ver.epoch || base.gen != s_ver.gen)
    {
        xSemaphoreGive(s_mu);
        return resErr(CFG_E_CONFLICT, "version moved");
    }
    CatMeta *m = findCat((uint16_t)catId);
    if (!m)
    {
        xSemaphoreGive(s_mu);
        return resErr(CFG_E_NOTFOUND, "cat not found");
    }
    if (!confirm)
    {
        NetStationRec *all = NULL;
        int n = 0;
        bool ok = readCatAll(m->file, CFG_STN_MAX, &all, &n);
        int cnt = ok ? n : -1;
        if (all)
            free(all);
        if (cnt > 0)
        {
            xSemaphoreGive(s_mu);
            return resErr(CFG_E_INVALID, "cat not empty, confirm required");
        }
    }
    /* 校验先于内存变更（附录 O，互审 P2-7）：原顺序先 s_catN-- 再判 0，报错返回后
     * 内存已 0 类未提交，GET /api/txt/net 会导出与 manifest 不符的 count=0 态 */
    if (s_catN == 1)
    {
        xSemaphoreGive(s_mu);
        return resErr(CFG_E_INVALID, "cannot delete last cat");
    }
    int idx = (int)(m - s_cats);
    for (int i = idx; i < s_catN - 1; i++)
        s_cats[i] = s_cats[i + 1];
    s_catN--;
    ConfigResult r = commitManifest(s_ver.epoch, s_ver.gen + 1);
    if (r.ok)
        reclaimNow(); /* 被删类文件失去引用 → 此处清除 */
    xSemaphoreGive(s_mu);
    return r;
}

ConfigResult configNetImportCat(int catId, const char *name,
                                const NetStationRec *st, int n, ConfigVersion base,
                                int *newCatId, ConfigVersion *newVer)
{
    if (!s_mounted || s_readonly)
        return resErr(CFG_E_READONLY, "storage readonly");
    if (n > CFG_STN_MAX)
        return resErr(CFG_E_TOOLARGE, "stations >128");
    if (n > 0 && !st)
        return resErr(CFG_E_PARAM, "st");
    xSemaphoreTake(s_mu, portMAX_DELAY);
    if (base.epoch != s_ver.epoch || base.gen != s_ver.gen)
    {
        xSemaphoreGive(s_mu);
        return resErr(CFG_E_CONFLICT, "version moved");
    }
    /* id 重映射：全局最大台 id 起分配；新类分配新 catId */
    uint16_t globalMax = 0;
    for (int i = 0; i < s_catN; i++)
    {
        uint16_t mx = maxIdInCatFile(s_cats[i].file);
        if (mx > globalMax)
            globalMax = mx;
    }
    NetStationRec *arr = NULL;
    if (n > 0)
    {
        arr = (NetStationRec *)malloc(sizeof(NetStationRec) * n);
        if (!arr)
        {
            xSemaphoreGive(s_mu);
            return resErr(CFG_E_IO, "oom");
        }
        for (int i = 0; i < n; i++)
        {
            arr[i] = st[i];
            arr[i].id = (uint16_t)(globalMax + 1 + i); /* 源 id 仅保序 */
            if (!validStation(&arr[i]))
            {
                free(arr);
                xSemaphoreGive(s_mu);
                return resErr(CFG_E_INVALID, "station %d invalid", i);
            }
        }
    }
    uint16_t useCatId;
    if (catId < 0)
    {
        if (s_catN >= CFG_CAT_MAX)
        {
            if (arr)
                free(arr);
            xSemaphoreGive(s_mu);
            return resErr(CFG_E_INVALID, "cats full(8)");
        }
        useCatId = 1;
        for (int i = 0; i < s_catN; i++)
            if (s_cats[i].id >= useCatId)
                useCatId = (uint16_t)(s_cats[i].id + 1);
    }
    else
    {
        if (!findCat((uint16_t)catId))
        {
            if (arr)
                free(arr);
            xSemaphoreGive(s_mu);
            return resErr(CFG_E_NOTFOUND, "cat not found");
        }
        useCatId = (uint16_t)catId;
    }
    CatMeta m = {};
    m.id = useCatId;
    snprintf(m.name, sizeof(m.name), "%s", name ? name : "");
    ConfigResult r = rewriteCat(&m, arr, n, true);
    if (arr)
        free(arr);
    if (r.ok)
    {
        if (newCatId)
            *newCatId = useCatId;
        if (newVer)
            *newVer = s_ver;
    }
    xSemaphoreGive(s_mu);
    return r;
}

/* ===== reseed 泛化（文本导入复用）：begin → catPush* → end ===== */
static uint16_t s_rsEpoch;
static bool s_rsActive = false;
static uint16_t s_rsStnId;

static ConfigResult reseedBegin(void)
{
    if (!s_mounted || s_readonly)
        return resErr(CFG_E_READONLY, "storage readonly");
    ConfigResult r = allocEpoch(&s_rsEpoch);
    if (!r.ok)
        return r;
    s_catN = 0;
    s_rsStnId = 1;
    s_rsActive = true;
    return resOk();
}

static ConfigResult reseedCatPush(const char *name, const NetStationRec *st, int n)
{
    if (!s_rsActive)
        return resErr(CFG_E_PARAM, "no reseed tx");
    if (s_catN >= CFG_CAT_MAX)
        return resErr(CFG_E_INVALID, "cats full(8)");
    CatMeta m = {};
    m.id = (uint16_t)(s_catN + 1);
    snprintf(m.name, sizeof(m.name), "%s", (name && name[0]) ? name : "分类");
    char newPath[64];
    catFilePath(newPath, sizeof(newPath), s_rsEpoch, 1, m.id);
    String tmpPath = String(newPath) + "_t.tmp";
    File f = LittleFS.open(tmpPath.c_str(), "w");
    if (!f)
        return resErr(CFG_E_IO, "reseed open fail");
    ConfigOut o = {catFilePut, &f};
    char head[80];
    int hl = snprintf(head, sizeof(head), "{\"schemaVer\":%u,\"id\":%u,\"st\":[",
                      CFG_SCHEMA_VER, (unsigned)m.id);
    f.write((const uint8_t *)head, (size_t)hl);
    long total = hl;
    for (int i = 0; i < n; i++)
    {
        NetStationRec rec = st[i];
        rec.id = s_rsStnId++; /* 全局重排（导入源 id 仅保序） */
        long part = cfgWriteCatObj(&o, &rec, i != 0);
        if (part < 0)
        {
            f.close();
            LittleFS.remove(tmpPath.c_str());
            return resErr(CFG_E_TOOLARGE, "cat over limit");
        }
        total += part;
    }
    f.write((const uint8_t *)"]}", 2);
    total += 2;
    f.close();
    if (total > CFG_CAT_BYTES_MAX)
    {
        LittleFS.remove(tmpPath.c_str());
        return resErr(CFG_E_TOOLARGE, "cat over limit");
    }
    File chk = LittleFS.open(tmpPath.c_str(), "r");
    if (!chk || chk.size() != (size_t)total)
    {
        if (chk)
            chk.close();
        LittleFS.remove(tmpPath.c_str());
        return resErr(CFG_E_IO, "reseed verify fail");
    }
    char *vbuf = (char *)malloc((size_t)total + 1);
    if (!vbuf)
    {
        chk.close();
        LittleFS.remove(tmpPath.c_str());
        return resErr(CFG_E_IO, "oom");
    }
    size_t got = chk.read((uint8_t *)vbuf, (size_t)total);
    chk.close();
    m.len = (uint32_t)total;
    m.crc = configCrc32((const uint8_t *)vbuf, got);
    free(vbuf);
    snprintf(m.file, sizeof(m.file), "%s", newPath);
    if (!LittleFS.rename(tmpPath.c_str(), newPath))
    {
        LittleFS.remove(tmpPath.c_str());
        return resErr(CFG_E_IO, "reseed rename fail");
    }
    s_cats[s_catN++] = m;
    return resOk();
}

/* 中止（未提交）：预留的 epoch 已消耗（分配器取 max 无碍）；孤儿文件由下次提交回收 */
static void reseedAbort(void)
{
    s_rsActive = false;
}

static ConfigResult reseedEnd(void)
{
    if (!s_rsActive)
        return resErr(CFG_E_PARAM, "no reseed tx");
    s_rsActive = false;
    if (s_catN == 0)
        return resErr(CFG_E_INVALID, "no cats produced");
    ConfigResult r = commitManifest(s_rsEpoch, 1);
    if (r.ok)
        reclaimNow();
    return r;
}

ConfigResult configNetReseed(void)
{
    xSemaphoreTake(s_mu, portMAX_DELAY);
    if (!s_netSrc)
    {
        xSemaphoreGive(s_mu);
        return resErr(CFG_E_PARAM, "no net source");
    }
    ConfigResult r = reseedBegin();
    if (r.ok)
    {
        int nc = s_netSrc->catCount();
        if (nc > CFG_CAT_MAX)
            nc = CFG_CAT_MAX;
        for (int c = 0; c < nc && r.ok; c++)
        {
            int cnt = s_netSrc->catStationCount(c);
            NetStationRec *arr = (NetStationRec *)malloc(sizeof(NetStationRec) * (cnt > 0 ? cnt : 1));
            if (!arr)
            {
                r = resErr(CFG_E_IO, "oom");
                break;
            }
            int n = 0;
            for (int i = 0; i < cnt; i++)
                if (s_netSrc->station(c, i, &arr[n]))
                    n++;
            r = reseedCatPush(s_netSrc->catName(c), arr, n);
            free(arr);
        }
        if (r.ok)
            r = reseedEnd();
    }
    xSemaphoreGive(s_mu);
    return r;
}

/* ===== FM 台名表（/cfg/radio/fmnames.json） ===== */
static void fmNamesPath(char *out, size_t cap)
{
    snprintf(out, cap, "/radio/fmnames.json");
}

struct FmBuildCtx
{
    uint32_t rev;
    const CtxFmName *fm;
    int n;
};
static long buildFmCb(char *buf, size_t cap, void *user, size_t *crcOff)
{
    FmBuildCtx *c = (FmBuildCtx *)user;
    ConfigFmEntry e[CTX_FM_MAX];
    for (int i = 0; i < c->n; i++)
        e[i] = {c->fm[i].freqKhz, c->fm[i].name};
    return cfgBuildFmJson(buf, cap, c->rev, e, c->n, crcOff);
}

bool configGetFmNames(CtxFmName *out, int cap, int *n, uint32_t *rev)
{
    if (!out || !n)
        return false;
    *n = 0;
    if (rev)
        *rev = 0;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    char path[48];
    fmNamesPath(path, sizeof(path));
    bool ok = false;
    if (LittleFS.exists(path))
    {
        File f = LittleFS.open(path, "r");
        if (f)
        {
            size_t len = f.size();
            if (len > 0 && len <= 16384)
            {
                char *raw = (char *)malloc(len + 1);
                if (raw)
                {
                    size_t got = f.read((uint8_t *)raw, len);
                    raw[got] = 0;
                    uint32_t stored = 0;
                    JsonDocument doc;
                    if (cfgVerifyCrcField(raw, got, &stored) == 0 &&
                        deserializeJson(doc, raw, got) == DeserializationError::Ok &&
                        (int)(doc["schemaVer"] | -1) == CFG_SCHEMA_VER)
                    {
                        if (rev)
                            *rev = (uint32_t)(doc["rev"] | 0);
                        JsonArray arr = doc["names"].as<JsonArray>();
                        int i = 0;
                        ok = true;
                        for (JsonObject o : arr)
                        {
                            if (i >= cap || i >= CTX_FM_MAX)
                                break;
                            out[i].freqKhz = (uint32_t)(o["f"] | 0);
                            snprintf(out[i].name, sizeof(out[i].name), "%s", (const char *)(o["n"] | ""));
                            i++;
                        }
                        *n = i;
                    }
                    free(raw);
                }
            }
            f.close();
        }
    }
    xSemaphoreGive(s_mu);
    return ok;
}

static ConfigResult writeFmNamesLocked(const CtxFmName *fm, int n)
{
    uint32_t curRev = 0;
    char path[48];
    fmNamesPath(path, sizeof(path));
    if (LittleFS.exists(path))
    {
        File f = LittleFS.open(path, "r");
        if (f)
        {
            char hb[80];
            size_t got = f.read((uint8_t *)hb, sizeof(hb) - 1);
            hb[got < sizeof(hb) - 1 ? got : sizeof(hb) - 1] = 0;
            const char *rv = strstr(hb, "\"rev\":");
            if (rv)
                curRev = (uint32_t)strtoul(rv + 6, NULL, 10);
            f.close();
        }
    }
    static FmBuildCtx bc; /* 持锁串行 */
    bc.rev = curRev + 1;
    bc.fm = fm;
    bc.n = n;
    return writeAtomic(path, buildFmCb, &bc, CFG_BAND_JSON_CAP);
}

ConfigResult configSetFmNames(const CtxFmName *fm, int n)
{
    if (!s_mounted || s_readonly)
        return resErr(CFG_E_READONLY, "storage readonly");
    if (n < 0 || n > CTX_FM_MAX)
        return resErr(CFG_E_INVALID, "fm count");
    for (int i = 0; i < n; i++)
        if (!cfgValidName(fm[i].name, CFG_NAME_MAX) || fm[i].freqKhz == 0)
            return resErr(CFG_E_INVALID, "fm[%d] invalid", i);
    xSemaphoreTake(s_mu, portMAX_DELAY);
    ConfigResult r = writeFmNamesLocked(fm, n);
    xSemaphoreGive(s_mu);
    return r;
}

/* ===== 频率别名表（/cfg/radio/freqalias.json） =====
 * 与 fmnames 完全独立；严格读取（不截断/不部分装载），rev 高水位防恢复复用。 */
static void freqAliasPath(char *out, size_t cap)
{
    snprintf(out, cap, "/radio/freqalias.json");
}

/* s_aliasRevHw/s_aliasSession/s_aliasWork 定义前置（configStoreInit 需要） */

static CtxFmName *aliasWorkLocked(void)
{
    if (!s_aliasWork)
    {
        s_aliasWork = (CtxFmName *)heap_caps_malloc(
            sizeof(CtxFmName) * CTX_ALIAS_MAX, MALLOC_CAP_SPIRAM);
        if (!s_aliasWork)
            s_aliasWork = (CtxFmName *)calloc(CTX_ALIAS_MAX, sizeof(CtxFmName));
    }
    return s_aliasWork;
}

/* 别名名称额外禁 JSON 转义字符：保证 12KB 写容量估算成立（不出现 2× 膨胀）。 */
static bool aliasNameOk(const char *s)
{
    if (!cfgValidNameStrict(s, CFG_NAME_MAX))
        return false;
    for (const char *p = s; *p; p++)
        if (*p == '"' || *p == '\\')
            return false;
    return true;
}

/* 读单个文件；exists 区分“不存在”和“存在但坏”。严格校验 schema/CRC/条数/
 * 频率/名称/升序/重复；任何一项不合法都整表拒绝（不发布部分缓存）。 */
static bool readFreqAliasFileLocked(const char *path, CtxFmName *out, int cap,
                                    int *n, uint32_t *rev, bool *exists, bool *ioFail)
{
    if (ioFail)
        *ioFail = false;
    *exists = LittleFS.exists(path);
    if (!*exists)
        return false;
    File f = LittleFS.open(path, "r");
    if (!f)
    {
        if (ioFail)
            *ioFail = true; /* 打开失败=瞬态 IO，不可当语义坏隔离 */
        return false;
    }
    size_t len = f.size();
    if (len == 0 || len > 16384)
    {
        f.close();
        return false;
    }
    char *raw = (char *)malloc(len + 1);
    if (!raw)
    {
        f.close();
        if (ioFail)
            *ioFail = true; /* OOM=瞬态 */
        return false;
    }
    size_t got = f.read((uint8_t *)raw, len);
    f.close();
    if (got != len)
    {
        free(raw);
        if (ioFail)
            *ioFail = true; /* 短读=瞬态 IO */
        return false;
    }
    raw[got] = 0;
    bool ok = false;
    uint32_t stored = 0;
    JsonDocument doc;
    bool crcOk = (cfgVerifyCrcField(raw, got, &stored) == 0);
    DeserializationError de = deserializeJson(doc, raw, got);
    if (de == DeserializationError::NoMemory)
    {
        free(raw);
        if (ioFail)
            *ioFail = true; /* 解析内存不足=瞬态，不可隔离主文件 */
        return false;
    }
    if (crcOk && de == DeserializationError::Ok &&
        (int)(doc["schemaVer"] | -1) == CFG_SCHEMA_VER)
    {
        JsonVariant vnames = doc["names"];
        JsonVariant vrev = doc["rev"];
        if (!vnames.is<JsonArray>() || !vrev.is<uint32_t>())
        {
            free(raw);
            return false; /* names 缺失/非数组、rev 缺失/类型错=损坏，不当空表 */
        }
        JsonArray arr = vnames.as<JsonArray>();
        int cnt = arr.size();
        if (cnt <= cap && cnt <= CTX_ALIAS_MAX && cnt <= CFG_ALIAS_MAX)
        {
            uint32_t last = 0;
            int i = 0;
            ok = true;
            for (JsonObject o : arr)
            {
                JsonVariant vf = o["f"];
                JsonVariant vn = o["n"];
                if (!vf.is<uint32_t>() || !vn.is<const char *>())
                {
                    ok = false;
                    break;
                }
                uint32_t khz = vf.as<uint32_t>();
                const char *nm = vn.as<const char *>();
                if (khz == 0 || khz > 200000 || (i && khz <= last) ||
                    !aliasNameOk(nm))
                {
                    ok = false;
                    break;
                }
                out[i].freqKhz = khz;
                snprintf(out[i].name, sizeof(out[i].name), "%s", nm);
                last = khz;
                i++;
            }
            if (ok)
            {
                *n = i;
                *rev = vrev.as<uint32_t>();
            }
        }
    }
    free(raw);
    return ok;
}

enum FreqAliasState
{
    FA_OK = 0,
    FA_MISSING,
    FA_CORRUPT,
    FA_IO
};

/* 主文件优先；主坏/缺失时回退 .bak；主坏且备份也坏=损坏（拒绝覆盖）。
 * mainBad=主文件存在但确定性语义/CRC 坏（可隔离）；ioFail=瞬态 IO/OOM（不可隔离）。 */
static FreqAliasState readFreqAliasesLocked(CtxFmName *out, int cap, int *n, uint32_t *rev,
                                            bool *mainBad, bool *ioFail)
{
    if (mainBad)
        *mainBad = false;
    if (ioFail)
        *ioFail = false;
    char path[48], bak[56];
    freqAliasPath(path, sizeof(path));
    snprintf(bak, sizeof(bak), "%s.bak", path);
    bool ex = false, bex = false, mainIo = false;
    int bn = 0;
    uint32_t brev = 0;
    if (readFreqAliasFileLocked(path, out, cap, n, rev, &ex, &mainIo))
    {
        if (*rev > s_aliasRevHw)
            s_aliasRevHw = *rev;
        return FA_OK;
    }
    if (mainIo)
    {
        if (ioFail)
            *ioFail = true;
        return FA_IO;
    }
    if (ex)
    {
        /* 主文件存在但坏：只有备份也有效才继续，否则整域损坏 */
        if (readFreqAliasFileLocked(bak, out, cap, &bn, &brev, &bex, NULL))
        {
            if (mainBad)
                *mainBad = true; /* 主坏备好：写前隔离坏主，防 writer 把坏主晋升为备份 */
            *n = bn;
            *rev = brev;
            if (*rev > s_aliasRevHw)
                s_aliasRevHw = *rev;
            LOG_PRINTF(CSTAG "freqalias read fallback bak rev=%lu\n", (unsigned long)brev);
            return FA_OK;
        }
        return FA_CORRUPT;
    }
    /* 主文件不存在：备份有效则恢复；备份也不存在=空表；备份存在但坏=损坏 */
    if (readFreqAliasFileLocked(bak, out, cap, &bn, &brev, &bex, NULL))
    {
        *n = bn;
        *rev = brev;
        if (*rev > s_aliasRevHw)
            s_aliasRevHw = *rev;
        LOG_PRINTF(CSTAG "freqalias read recovered bak rev=%lu\n", (unsigned long)brev);
        return FA_OK;
    }
    if (bex)
        return FA_CORRUPT;
    *n = 0;
    *rev = 0;
    return FA_MISSING;
}

bool configGetFreqAliases(CtxFmName *out, int cap, int *n, uint32_t *rev)
{
    if (!out || !n || cap <= 0)
        return false;
    uint32_t rv = 0;
    if (!rev)
        rev = &rv;
    *n = 0;
    *rev = 0;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    FreqAliasState st = readFreqAliasesLocked(out, cap, n, rev, NULL, NULL);
    xSemaphoreGive(s_mu);
    return st == FA_OK || st == FA_MISSING;
}

uint32_t configFreqAliasSession(void)
{
    return s_aliasSession;
}

/* 主文件存在但语义/CRC 坏、备份有效：写前把坏主挪 .bad，让 writeAtomic 看到
 * “主缺失+备有效”，从而保留唯一好备份。 */
static ConfigResult quarantineAliasMainLocked(void)
{
    char path[48], bad[56];
    freqAliasPath(path, sizeof(path));
    snprintf(bad, sizeof(bad), "%s.bad", path);
    if (!LittleFS.exists(path))
        return resOk();
    if (LittleFS.exists(bad))
        LittleFS.remove(bad);
    if (!LittleFS.rename(path, bad))
        return resErr(CFG_E_IO, "alias bad main quarantine fail");
    LOG_PRINTF(CSTAG "freqalias quarantine bad main -> .bad\n");
    return resOk();
}

static ConfigResult writeFreqAliasesLocked(const CtxFmName *fm, int n, uint32_t newRev)
{
    char path[48];
    freqAliasPath(path, sizeof(path));
    static FmBuildCtx bc; /* 持锁串行 */
    bc.rev = newRev;
    bc.fm = fm;
    bc.n = n;
    ConfigResult r = writeAtomic(path, buildFmCb, &bc, CFG_ALIAS_JSON_CAP);
    if (r.ok)
        LOG_PRINTF(CSTAG "alias write rev=%lu n=%d\n", (unsigned long)newRev, n);
    return r;
}

ConfigResult configMutateFreqAlias(uint32_t khz, const char *name,
                                   uint32_t *outRev, bool *changed)
{
    if (outRev)
        *outRev = 0;
    if (changed)
        *changed = false;
    if (khz == 0)
        return resErr(CFG_E_PARAM, "khz");
    if (name && name[0] && !aliasNameOk(name))
        return resErr(CFG_E_INVALID, "台名不合法（≤48字节，不含引号/反斜杠/换行）");
    if (!s_mounted || s_readonly)
        return resErr(CFG_E_READONLY, "storage readonly");
    xSemaphoreTake(s_mu, portMAX_DELAY);
    CtxFmName *work = aliasWorkLocked();
    if (!work)
    {
        xSemaphoreGive(s_mu);
        return resErr(CFG_E_IO, "alias work oom");
    }
    int n = 0;
    uint32_t rev = 0;
    bool mainBad = false, ioFail = false;
    FreqAliasState st = readFreqAliasesLocked(work, CTX_ALIAS_MAX, &n, &rev, &mainBad, &ioFail);
    if (st == FA_CORRUPT || st == FA_IO)
    {
        xSemaphoreGive(s_mu);
        return resErr(CFG_E_IO, st == FA_IO ? "alias io fail" : "alias file corrupt");
    }
    bool ch = false;
    int pos = 0;
    while (pos < n && work[pos].freqKhz < khz)
        pos++;
    bool hit = (pos < n && work[pos].freqKhz == khz);
    if (!name || !name[0])
    {
        if (hit)
        {
            memmove(work + pos, work + pos + 1, sizeof(CtxFmName) * (size_t)(n - pos - 1));
            n--;
            ch = true;
        }
    }
    else if (hit)
    {
        if (strcmp(work[pos].name, name) != 0)
        {
            snprintf(work[pos].name, sizeof(work[pos].name), "%s", name);
            ch = true;
        }
    }
    else
    {
        if (n >= CTX_ALIAS_MAX)
        {
            xSemaphoreGive(s_mu);
            return resErr(CFG_E_INVALID, "别名已满(%d)", CTX_ALIAS_MAX);
        }
        memmove(work + pos + 1, work + pos, sizeof(CtxFmName) * (size_t)(n - pos));
        work[pos].freqKhz = khz;
        snprintf(work[pos].name, sizeof(work[pos].name), "%s", name);
        n++;
        ch = true;
    }
    uint32_t newRev = (s_aliasRevHw > rev ? s_aliasRevHw : rev) + 1;
    ConfigResult r = resOk();
    if (ch)
    {
        if (mainBad)
        {
            r = quarantineAliasMainLocked();
            if (!r.ok)
            {
                xSemaphoreGive(s_mu);
                return r;
            }
        }
        r = writeFreqAliasesLocked(work, n, newRev);
        if (r.ok)
            s_aliasRevHw = newRev;
        else
            newRev = rev; /* 写失败：页面不应拿未落盘 rev 等应用 */
    }
    if (outRev)
        *outRev = ch && r.ok ? newRev : rev;
    if (changed)
        *changed = ch && r.ok;
    xSemaphoreGive(s_mu);
    return r;
}

ConfigResult configClearFreqAliases(uint32_t *outRev)
{
    if (outRev)
        *outRev = 0;
    if (!s_mounted || s_readonly)
        return resErr(CFG_E_READONLY, "storage readonly");
    xSemaphoreTake(s_mu, portMAX_DELAY);
    CtxFmName *work = aliasWorkLocked();
    if (!work)
    {
        xSemaphoreGive(s_mu);
        return resErr(CFG_E_IO, "alias work oom");
    }
    int n = 0;
    uint32_t rev = 0;
    bool mainBad = false, ioFail = false;
    FreqAliasState st = readFreqAliasesLocked(work, CTX_ALIAS_MAX, &n, &rev, &mainBad, &ioFail);
    if (st == FA_CORRUPT || st == FA_IO)
    {
        xSemaphoreGive(s_mu);
        return resErr(CFG_E_IO, st == FA_IO ? "alias io fail" : "alias file corrupt");
    }
    if (mainBad)
    {
        ConfigResult q = quarantineAliasMainLocked();
        if (!q.ok)
        {
            xSemaphoreGive(s_mu);
            return q;
        }
    }
    uint32_t newRev = (s_aliasRevHw > rev ? s_aliasRevHw : rev) + 1;
    ConfigResult r = writeFreqAliasesLocked(work, 0, newRev);
    if (r.ok)
        s_aliasRevHw = newRev;
    if (outRev)
        *outRev = r.ok ? newRev : rev;
    xSemaphoreGive(s_mu);
    return r;
}

/* ===== 配置文本导入/导出 ===== */
struct TxtImpCtx
{
    ConfigResult r;
};
static void txtOnCat(void *user, const char *name, const NetStationRec *st, int n)
{
    TxtImpCtx *c = (TxtImpCtx *)user;
    if (c->r.ok)
        c->r = reseedCatPush(name, st, n);
}

ConfigResult configTxtImport(const char *text, size_t len, int scope,
                             void (*report)(void *, const char *), void *repCtx)
{
    (void)len;
    if (!text || !text[0])
        return resErr(CFG_E_PARAM, "空文本");
    if (scope != CFG_TXT_FM && scope != CFG_TXT_NET && scope != CFG_TXT_ALL)
        return resErr(CFG_E_PARAM, "scope");
    if (!s_mounted || s_readonly)
        return resErr(CFG_E_READONLY, "storage readonly");
    NetStationRec *stBuf = (NetStationRec *)malloc(sizeof(NetStationRec) * CFG_STN_MAX);
    CtxFmName *fmBuf = (CtxFmName *)malloc(sizeof(CtxFmName) * CTX_FM_MAX);
    if (!stBuf || !fmBuf)
    {
        free(stBuf);
        free(fmBuf);
        return resErr(CFG_E_IO, "oom");
    }
    xSemaphoreTake(s_mu, portMAX_DELAY);
    ConfigResult r = resOk();
    bool netTx = false;
    if (scope != CFG_TXT_FM)
    {
        r = reseedBegin(); /* 目录域：独立恢复事务（预留 epoch） */
        netTx = r.ok;
    }
    CtxSummary sum = {};
    if (r.ok)
    {
        TxtImpCtx ic = {resOk()};
        CtxParser p;
        ctxParserInit(&p, (scope == CFG_TXT_FM) ? NULL : txtOnCat, report, &ic, stBuf, fmBuf);
        const char *q = text;
        char *line = (char *)malloc(8192);
        if (line)
        {
            while (*q && ic.r.ok)
            {
                const char *e = strchr(q, '\n');
                size_t L = e ? (size_t)(e - q) : strlen(q);
                if (L >= 8192)
                    L = 8191;
                memcpy(line, q, L);
                line[L] = 0;
                ctxFeedLine(&p, line);
                if (!e)
                    break;
                q = e + 1;
            }
            free(line);
        }
        else
            ic.r = resErr(CFG_E_IO, "oom");
        sum = p.sum;
        r = ic.r;
        if (r.ok)
        {
            if (scope == CFG_TXT_FM)
            {
                if (sum.fmN == 0)
                    r = resErr(CFG_E_INVALID, "未发现有效 stationname 条目");
            }
            else
            {
                if (sum.catsOut == 0 && (scope == CFG_TXT_NET || sum.fmN == 0))
                {
                    if (netTx)
                        reseedAbort(); /* 无目录内容：不提交空 manifest */
                    if (scope == CFG_TXT_NET)
                        r = resErr(CFG_E_INVALID, "未发现有效分类块");
                    /* ALL 且仅有 FM：目录不动 */
                }
                else if (sum.catsOut > 0)
                    r = reseedEnd();
            }
        }
        else if (netTx)
            reseedAbort(); /* 解析中途失败：中止事务 */
    }
    if (r.ok && sum.fmN > 0 && scope != CFG_TXT_NET)
        r = writeFmNamesLocked(fmBuf, sum.fmN); /* 锁内内核（公开版自取锁，不可重入） */
    xSemaphoreGive(s_mu);
    /* 汇总报告 */
    if (report && repCtx)
    {
        char b[160];
        snprintf(b, sizeof(b), "汇总：分类 %d 个（整类归零 %d）；电台 %d 行；FM 台名 %d 条",
                 sum.catsOut, sum.catZero, sum.stations, sum.fmN);
        report(repCtx, b);
        if (sum.wifiIgnored)
        {
            snprintf(b, sizeof(b), "已忽略 %d 行 Wi-Fi 凭据（ssid/pass，防密码明文扩散）", sum.wifiIgnored);
            report(repCtx, b);
        }
    }
    free(stBuf);
    free(fmBuf);
    return r;
}

/* 内置台名表兜底填充（2026-10-27 用户定案附录 T：内置数据配置中心可见可调，不许程序内写死）。
 * 无用户台名文件时导出回落 StationNames.h——门户所见与设备显示兜底同源单一数据源；
 * 用户一经保存即以用户数据为准（文件存在即不再回落，含用户有意清删的语义）。
 * 台名预裁剪到 CFG_NAME_MAX 整字符（ctxClipUtf8，附录 N 同语义）：内置表个别长名
 * （如 63B 的廊坊新闻台全称）超 48B 规范，先裁=门户所见即保存所得，避免首存意外截断。 */
static int builtinFmFill(CtxFmName *out, int cap)
{
    int n = (int)(sizeof(RADIO_STATION_NAMES) / sizeof(RADIO_STATION_NAMES[0]));
    if (n > cap)
        n = cap;
    for (int i = 0; i < n; i++)
    {
        out[i].freqKhz = RADIO_STATION_NAMES[i].freqKhz;
        ctxClipUtf8(out[i].name, sizeof(out[i].name), RADIO_STATION_NAMES[i].name);
    }
    return n;
}

/* 有效 FM 台名表（RC 配置页「频率名称」；docs/远程控制配置页五项修复方案.md §3.3）。
 * 语义与 configTxtExport 的兜底逐字一致：用户文件存在且非空 → 用户表；无文件/空表 →
 * 内置表（ConfigStore.cpp 内既有注释称「文件存在即不再回落」，但导出代码以 fmN==0
 * 回落为准——本函数跟随代码行为，保证门户配置文档/RC 页/设备显示三处同源）。 */
bool configGetFmNamesEffective(CtxFmName *out, int cap, int *n, uint32_t *rev, bool *builtin)
{
    if (!out || !n)
        return false;
    bool ok = configGetFmNames(out, cap, n, rev);
    if (ok && *n > 0)
    {
        if (builtin)
            *builtin = false;
        return true;
    }
    *n = builtinFmFill(out, cap);
    if (rev)
        *rev = 0;
    if (builtin)
        *builtin = true;
    return true;
}

bool configTxtExport(void (*emit)(void *, const char *, size_t), void *ctx, int scope)
{
    if (!emit || !s_mounted)
        return false;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    String out;
    if (scope != CFG_TXT_NET) /* FM 台名行（无用户表→内置表兜底，附录 T；页面所见即设备显示所查） */
    {
        CtxFmName fm[CTX_FM_MAX];
        int fmN = 0;
        char path[48];
        fmNamesPath(path, sizeof(path));
        if (LittleFS.exists(path))
        {
            File f = LittleFS.open(path, "r");
            if (f)
            {
                size_t len = f.size();
                if (len > 0 && len <= 16384)
                {
                    char *raw = (char *)malloc(len + 1);
                    if (raw)
                    {
                        size_t got = f.read((uint8_t *)raw, len);
                        raw[got] = 0;
                        uint32_t stored = 0;
                        JsonDocument doc;
                        if (cfgVerifyCrcField(raw, got, &stored) == 0 &&
                            deserializeJson(doc, raw, got) == DeserializationError::Ok)
                        {
                            for (JsonObject o : doc["names"].as<JsonArray>())
                            {
                                if (fmN >= CTX_FM_MAX)
                                    break;
                                fm[fmN].freqKhz = (uint32_t)(o["f"] | 0);
                                snprintf(fm[fmN].name, sizeof(fm[fmN].name), "%s", (const char *)(o["n"] | ""));
                                fmN++;
                            }
                        }
                        free(raw);
                    }
                }
                f.close();
            }
        }
        if (fmN == 0)
            fmN = builtinFmFill(fm, CTX_FM_MAX); /* 附录 T：无用户表→内置表（可见可调） */
        if (fmN > 0)
        {
            out += "stationname = ";
            for (int i = 0; i < fmN; i++)
            {
                if (i)
                    out += ",";
                /* 台名内半角逗号会破坏单行条目格式：导出时替换为空格（罕见，方案注记） */
                String nm = String(fm[i].name);
                nm.replace(",", " ");
                out += String((unsigned long)fm[i].freqKhz) + "=" + nm;
            }
            out += "\n";
        }
    }
    if (scope != CFG_TXT_FM) /* 分类块 */
    {
        out += "NET_CATEGORY_COUNT = " + String(s_catN) + "\n";
        for (int c = 0; c < s_catN; c++)
        {
            out += "CATEGORY_NAME_" + String(c) + " = \"" + String(s_cats[c].name) + "\"\n";
            out += "CATEGORY_CONTENT_" + String(c) + "_START\n";
            int page = 0, got = 0;
            do
            {
                NetStationRec st[20];
                got = 0;
                if (!readCatStations(s_cats[c].file, st, 20, &got, page * 20))
                    break;
                for (int i = 0; i < got; i++)
                {
                    String nm = String(st[i].name);
                    nm.replace(",", " ");
                    out += nm + "," + String(st[i].url) + "\n";
                }
                page++;
            } while (got == 20);
            out += "CATEGORY_CONTENT_" + String(c) + "_END\n";
        }
    }
    xSemaphoreGive(s_mu);
    emit(ctx, out.c_str(), out.length());
    return true;
}
