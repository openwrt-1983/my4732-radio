/* WebDavUI.cpp — 「定阅播放」页面实现（详见 WebDavUI.h）
 *
 * 架构（互审后定案，docs/WebDAV订阅播放方案.md v3 §3.1）：
 * - 播放通道：netradio_cmd_play_ext_ex(url, name, NET_EXT_TAG_WEBDAV)（唯一 Audio
 *   实例归属 NetRadio ext 槽）；仲裁由本页 LVGL 侧显式 cast_arb_take(NET)+
 *   radio_cmd_power(false)（play_ext 不含仲裁）。
 * - 连播：worker 四态机 IDLE/PENDING/PLAYING/STOPPING；终态经
 *   netradio_ext_ended_consume_tag(NET_EXT_TAG_WEBDAV)；近尾 DECODE_FAIL 兜底
 *   （dlnaEndedAsEof 判据）；SUPERSEDED 停队（STOP_BY_USER 不推进）。
 * - 浏览：PROPFIND Depth:1 XML 流式扫描（lib/WebDav），条目数组 PSRAM 单块。
 * - WiFi：进页 netradio_cmd_ext_enter() 持网；LV_EVENT_DELETE 无条件
 *   netradio_cmd_stop()（释放持网+停播同一钩子）。
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "WebDavUI.h"
#include "../AppUI/AppUI.h"
#include "../DialEncoder/DialEncoder.h"
#include "../HwKeys/HwKeys.h" /* KeyCtx */
#include "../RadioUI/RadioUiHw.h" /* uiMillis（板载 millis/sim 桩双形态） */
#include "../NetRadio/NetRadio.h"
#include "../VolumeMap/VolumeMap.h" /* 全局音量真源（§10.3-2 音量弹层） */
#include "WdPlaySkin.h"             /* 播放覆盖层六皮肤（§13 方案） */
#include "../Radio/Radio.h"
#include "../CastSvc/CastService.h"
#include "../WebDav/WebDav.h"
#include "../WebDav/WebDavCfg.h"
#include "../WifiCreds/WifiCreds.h" /* 2026-11-02 ext 态 WiFi 轮换（wifiCredsBeginAt/终态事件） */
#include "../UiTheme/UiTheme.h"
#include "../UiFont/UiFont.h"
#include "../WdavDiag/WdavDiag.h" /* 定位期：分阶段堆完整性检查点 */
#ifdef SIM_BUILD
/* sim 形态：Preferences 桩（RAM）；socket 头裁剪（worker 不真连，UI 流程可验） */
#include <string>
struct Preferences
{
    bool begin(const char *, bool = false) { return true; }
    void end() {}
    std::string getString(const char *, const char *d = "") { return d; }
    void putString(const char *, const char *) {}
};
#else
#include <Preferences.h>
#include <WiFiClientSecure.h>
#include <lwip/sockets.h>
#include <lwip/netdb.h>
#include <fcntl.h>
#include <errno.h>
#endif

#define WDAV_MAX_ROWS 8 /* 列表可见行数（170 高度布局） */
/* PROPFIND 响应缓冲（PSRAM，浏览期临时）：条目上限 256 条，实测《三体》全集1
 * 57 条=58KB（≈1KB/条，2026-11-11 真机）；原 48KB 会把 57 条截成 45 条。
 * 384KB ≈ 1.5 倍余量（256 条约 256KB + chunk 块头），浏览结束即 free，不常驻。 */
#define WDAV_RESP_CAP (384 * 1024)
#include <string.h>
#include <stdio.h>

/* ================= 配置（NVS，门户「订阅播放」段写入；M4 简化段） ================= */

static char s_cfgUrl[WDAV_URL_CAP];   /* 服务器 URL（http(s)://host[:port][/path]/） */
static char s_cfgUser[64];
static char s_cfgPwd[64];
static char s_cfgDir[WDAV_CFG_DIR_CAP]; /* 初始目录（归一后，空=根） */
static bool s_cfgPending = false;       /* w 钩子写标志：下次 davCreate 生效（P2-11） */

/* 2026-11-19 OpenWrt 兼容批：cfgUrl 拆解派生（RFC 4918 href 语义修正）
 *   s_origin  = scheme://host[:port]（连接用）
 *   s_basePath= cfgUrl 的路径部分（挂载前缀，归一为 "/" 或 "/dav/"）
 *   s_rootDir = 初始目录的挂载点相对形态（""=挂载根；上翻下界） */
static char s_origin[160];
static char s_basePath[WDAV_CFG_URL_CAP];
static char s_rootDir[WDAV_CFG_DIR_CAP];
static bool s_cfgDerived = false;

static void cfgLoad()
{
    if (s_cfgUrl[0])
        return; /* RAM 已有配置（门户 cfg_set / sim 场景注入）：不覆盖 */
    Preferences p;
    if (p.begin("webdav", true))
    {
        snprintf(s_cfgUrl, sizeof(s_cfgUrl), "%s", p.getString("url", "").c_str());
        snprintf(s_cfgUser, sizeof(s_cfgUser), "%s", p.getString("user", "").c_str());
        snprintf(s_cfgPwd, sizeof(s_cfgPwd), "%s", p.getString("pwd", "").c_str());
        snprintf(s_cfgDir, sizeof(s_cfgDir), "%s", p.getString("dir", "").c_str());
        p.end();
    }
    else
    {
        s_cfgUrl[0] = s_cfgUser[0] = s_cfgPwd[0] = s_cfgDir[0] = 0;
    }
    s_cfgPending = false;
    s_cfgDerived = false; /* 2026-11-19：NVS 装载后重算派生 */
}

/* 派生 origin/basePath/rootDir（幂等；cfg 变化后由 davCreate 重算） */
static void cfgDerive()
{
    if (webdav_cfg_split(s_cfgUrl, s_origin, sizeof(s_origin),
                         s_basePath, sizeof(s_basePath)) != 0)
    {
        s_origin[0] = 0;
        snprintf(s_basePath, sizeof(s_basePath), "/");
    }
    s_rootDir[0] = 0;
    if (s_cfgDir[0])
    {
        char rel[WDAV_CFG_DIR_CAP];
        if (webdav_href_to_rel(s_basePath, s_cfgDir, rel, sizeof(rel)) > 0 &&
            strcmp(rel, "/") != 0)
            snprintf(s_rootDir, sizeof(s_rootDir), "%s", rel);
    }
    s_cfgDerived = true;
}

/* N-3：门户 GET 访问器（首行 cfgLoad 保证重启后未进页也可读 NVS） */
void webdavui_cfg_get(char *url, size_t urlCap, char *user, size_t userCap,
                      char *dir, size_t dirCap, bool *pwdSet, bool *has)
{
    cfgLoad();
    snprintf(url, urlCap, "%s", s_cfgUrl);
    snprintf(user, userCap, "%s", s_cfgUser);
    snprintf(dir, dirCap, "%s", s_cfgDir);
    if (pwdSet) *pwdSet = (s_cfgPwd[0] != 0);
    if (has) *has = (s_cfgUrl[0] != 0);
}

void webdavui_cfg_set(const char *url, const char *user, const char *pwd, const char *dir)
{
    /* pwd=NULL = "保留原密码"（缺字段语义，N-6/P0-4）：从 NVS 读回当前值 */
    char keepPwd[64];
    keepPwd[0] = 0;
    if (!pwd)
    {
        Preferences rp;
        if (rp.begin("webdav", true))
        {
            snprintf(keepPwd, sizeof(keepPwd), "%s", rp.getString("pwd", "").c_str());
            rp.end();
        }
        pwd = keepPwd;
    }
    Preferences p;
    if (p.begin("webdav", false))
    {
        p.putString("url", url ? url : "");
        p.putString("user", user ? user : "");
        p.putString("pwd", pwd ? pwd : "");
        p.putString("dir", dir ? dir : "");
        p.end();
    }
    snprintf(s_cfgUrl, sizeof(s_cfgUrl), "%s", url ? url : "");
    snprintf(s_cfgUser, sizeof(s_cfgUser), "%s", user ? user : "");
    snprintf(s_cfgPwd, sizeof(s_cfgPwd), "%s", pwd ? pwd : "");
    snprintf(s_cfgDir, sizeof(s_cfgDir), "%s", dir ? dir : "");
    s_cfgDerived = false; /* 2026-11-19：配置变更 → 下次使用前重算 origin/basePath/rootDir */
}

bool webdavui_cfg_ready()
{
    cfgLoad(); /* 懒加载兜底（幂等，RAM 有值即短路）：RC status wd 块首拍就能见到
                * 配置——2.26.17 真机实锤「重启后首个 status wd=null=页面误判未配置」
                * （此前只有 /api/rc/webdav GET 与 davCreate 会触发 cfgLoad） */
    return s_cfgUrl[0] != 0;
}

/* ================= 状态 ================= */

enum WdUiState : uint8_t
{
    WD_LIST = 0,   /* 一级目录（分类） */
    WD_FILES,      /* 二级文件列表 */
    WD_PLAYING,    /* 播放覆盖层 */
};
static WdUiState s_state = WD_LIST;

static WebDavEntry *s_entries = nullptr; /* 当前目录条目（PSRAM 单块，worker 写） */
static int s_entryN = 0;
static int s_entryCap = 0;
static bool s_truncated = false;         /* 条目超 256 截断提示 */

static char s_curDir[WDAV_PATH_CAP];     /* 当前浏览目录（服务器相对路径，percent-encoded） */
static int s_focus = 0;                  /* 列表焦点行 */

/* 连播队列（二级文件列表即队列） */
static int s_cur = -1;                   /* 当前播放项（-1=无） */
static bool s_stopByUser = false;

/* 播放态旋转换集停稳锚（§10.3-1，照抄网收 s_settleAt 惯用法） */
static int s_dialOff = 0;                /* 相对偏移（提交时按当时 s_cur 重算，防 EOF 前进竞态） */
static uint32_t s_dialAtMs = 0;          /* 最近一次旋转时刻 */

/* worker↔LVGL 快照（互斥保护轻量：volatile+单写者） */
static volatile bool s_refreshReq = false;      /* 列表数据已更新（LVGL 重建行） */
static volatile bool s_busyReq = false;         /* 加载中提示 */
static volatile bool s_playStateDirty = false;  /* 播放覆盖层刷新 */
/* §14 加载阶段反馈（用户 B354 报「卡在上面不知道加载成功没」）：worker 写阶段文本/
 * 失败码，LVGL 300ms tick 显示——弱网下 30s WiFi 等待+3s 连接+8s 响应全程可见 */
static volatile char s_phaseTxt[48];  /* 当前阶段（如「连接WiFi… 12s」） */
static volatile int s_loadFailRc = 0; /* 最近一次加载失败码（0=无；点击重试用） */

/* worker 连播四态机 */
enum WdWorkerState : uint8_t
{
    WWS_IDLE = 0,
    WWS_PENDING,   /* play_ext 已投，等 owner==WEBDAV 自检 */
    WWS_PLAYING,
};
static volatile uint8_t s_wws = WWS_IDLE;
static uint32_t s_selfCheckMs = 0;
static uint32_t s_failStreak = 0;
static int s_lastPlaySec = -1;        /* dur==0 退化路径观测（审查缺陷6） */
static uint32_t s_playSecStallMs = 0; /* playSeconds 最近一次变化时刻 */
static int s_stallRetried = 0;        /* STALL 重试 1 次标记（当前曲目） */
static int s_pendRetry = 0;           /* §12：PENDING 自检失败重投计数（成功起播清零） */

/* worker 请求槽（LVGL → worker，单槽 latest-wins） */
enum WdCmd : uint8_t
{
    WCMD_NONE = 0,
    WCMD_LOAD_DIR,   /* s_pendingPath = 目标目录 */
    WCMD_QUIT,       /* 退出（停队+自灭准备） */
};
static volatile uint8_t s_wcmd = WCMD_NONE;
static char s_pendingPath[WDAV_PATH_CAP];

/* ===== RC 远控桥状态（docs/远程控制WebDAV页签方案.md §6.1/§8；2026-11-14）=====
 * 第三并发方（rcTask HTTP）接入：共享态统一 s_rcMu 收口（§8 保护集）；
 * 浏览代数 gen 单向自增=页面刷新判据；待播槽=RC 点播跳页的跨 davCreate 载体。
 * 放松原子：s_cur/s_wws（显示性数据，快照读容忍短暂陈旧）。 */
#ifndef SIM_BUILD
#include <freertos/semphr.h>
static SemaphoreHandle_t s_rcMu = NULL;
static StaticSemaphore_t s_rcMuBuf; /* 静态互斥（零堆，互审 P2-7） */
static portMUX_TYPE s_rcMuMux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t rcMuEnsure(void)
{
    SemaphoreHandle_t m;
    portENTER_CRITICAL(&s_rcMuMux);
    if (!s_rcMu)
        s_rcMu = xSemaphoreCreateMutexStatic(&s_rcMuBuf); /* 纯内存初始化，临界区内安全 */
    m = s_rcMu;
    portEXIT_CRITICAL(&s_rcMuMux);
    return m;
}
/* 持锁纪律（方案 §8）：锁内禁 vTaskDelay/socket/LVGL/cast_arb_take；禁嵌套。 */
#define RC_LOCK()                              \
    do                                         \
    {                                          \
        SemaphoreHandle_t m_ = rcMuEnsure();   \
        xSemaphoreTake(m_, portMAX_DELAY);     \
    } while (0)
#define RC_UNLOCK() xSemaphoreGive(s_rcMu)
#else
#define RC_LOCK() (void)0
#define RC_UNLOCK() (void)0
#endif
static volatile uint32_t s_gen = 0;      /* 浏览代数：worker 每次加载完成（含失败）+1 */
static volatile int s_rcAutoPlay = -1;   /* RC 点播待播槽（-1=无；davCreate 消费/离页作废） */
/* 待播挂槽时的目录快照（真机 2.26.17 首烧实锤：gen 复核判据不可用——davCreate
 * 自身的重载必把 gen 推进一拍，挂槽 gen 恒落后=自动起播被自己丢弃；改用目录
 * 快照比对，同时封「arm→davCreate 间被并发 NAV 改向」的窗口） */
static char s_rcAutoPlayDir[WDAV_PATH_CAP];
static char s_loadSnap[WDAV_PATH_CAP];   /* worker 私有：取令牌时的路径快照（§8 R2——
                                          * 剥首项/写回 s_curDir 一律用快照，禁读全局
                                          * s_pendingPath，防 busy 期被改写产生 A/B 错位） */
static lv_obj_t *s_scr = NULL;           /* 本页屏身份（worker 空闲自灭判据用，声明前移） */

#ifndef SIM_BUILD
static TaskHandle_t s_worker = NULL;
static StackType_t *s_workerStack = NULL;   /* 静态栈 6KB（BSS，互审 P2 口径） */
static StaticTask_t s_workerTcb;
#else
static int s_workerUnused = 0; /* sim：无任务实体（worker_kick 桩） */
#endif

/* ================= worker 任务 ================= */

/* 挂载点相对路径归一/判等（sim 假体与真机解析共用）：
 * "" → "/"；保证前导 '/'；非根补尾 '/'。 */
static void rel_norm(const char *in, char *out, size_t cap)
{
    if (!in || !in[0])
    {
        snprintf(out, cap, "/");
        return;
    }
    size_t n = strlen(in);
    if (n + 2 >= cap)
    {
        snprintf(out, cap, "%s", in);
        return;
    }
    if (in[0] != '/')
    {
        out[0] = '/';
        memcpy(out + 1, in, n + 1);
        ++n;
    }
    else
    {
        memcpy(out, in, n + 1);
    }
    if (n > 1 && out[n - 1] != '/')
    {
        out[n++] = '/';
        out[n] = 0;
    }
}

static bool rel_eq(const char *a, const char *b)
{
    /* 挂载点相对路径实际长度 ≤ href 上限 + basePath；用 640 栈缓冲（非 2KB×2） */
    char x[WDAV_HREF_CAP + 128], y[WDAV_HREF_CAP + 128];
    rel_norm(a, x, sizeof(x));
    rel_norm(b, y, sizeof(y));
    return strcmp(x, y) == 0;
}

#ifdef SIM_BUILD
/* sim 形态：不真连，按目录名注入假条目（场景出图用：一级=分类目录，二级=WMA 文件。
 * 名称取真实三体样本，专验中文渲染与行几何；真机链路由 §9a 非阻塞版承担。
 * §13：二级列表生成 47 项（互审 F-5：验证两位数集数与长文件名）
 * 2026-11-19：假体按 s_basePath 产出「服务器根 href」再走 webdav_href_to_rel 归一，
 * 与真机同账（wdavdav 场景验证子路径挂载）。 */
static void sim_add_entry(const char *sub, const char *name, bool isDir)
{
    if (s_entryN >= s_entryCap)
        return;
    WebDavEntry *e = &s_entries[s_entryN];
    memset(e, 0, sizeof(*e));
    snprintf(e->name, sizeof(e->name), "%s", name);
    char srv[WDAV_PATH_CAP], rel[WDAV_PATH_CAP];
    if (webdav_rel_to_reqpath(s_basePath, sub, srv, sizeof(srv)) > 0 &&
        webdav_href_to_rel(s_basePath, srv, rel, sizeof(rel)) > 0)
        snprintf(e->href, sizeof(e->href), "%s", rel);
    e->isDir = isDir;
    ++s_entryN;
}

static void sim_strip_self(const char *dirPath)
{
    /* 真实服务器会回自条目：假体也追加一条，再用与真机同判据（rel_eq）剥离，
     * 使 wdavdav 场景真正覆盖「子路径挂载 + 自条目剥离」。 */
    char sub[WDAV_PATH_CAP];
    snprintf(sub, sizeof(sub), "%s", (dirPath && dirPath[0]) ? dirPath : "/");
    sim_add_entry(sub, "self", true);
    int w = 0;
    for (int i = 0; i < s_entryN; ++i)
        if (!rel_eq(s_entries[i].href, dirPath))
            s_entries[w++] = s_entries[i];
    s_entryN = w;
}

static int worker_propfind_impl(const char *dirPath)
{
    /* §14 失败态出图：sim 配置 URL 端口==1（wdavfail 场景）→ 模拟连接超时 */
    if (strstr(s_cfgUrl, ":1/"))
        return -107;
    if (!s_cfgDerived)
        cfgDerive();
    static const char *kRoot[] = {"三体一", "三体二"};
    if (!s_entries)
    {
        s_entries = (WebDavEntry *)calloc(64, sizeof(WebDavEntry));
        s_entryCap = s_entries ? 64 : 0;
    }
    if (!s_entries)
        return -109;
    s_entryN = 0;
    bool root = (dirPath == NULL || dirPath[0] == 0 || strcmp(dirPath, "/") == 0);
    if (root)
    {
        for (int i = 0; i < 2; ++i)
        {
            char sub[64];
            snprintf(sub, sizeof(sub), "/%s/", kRoot[i]);
            sim_add_entry(sub, kRoot[i], true);
        }
        sim_strip_self(dirPath);
        return s_entryN;
    }
    static const char *kTitles[47] = {
        "003三体-【2007年】台球", "004三体-【2007年】射手和农场主", "005三体-【2007年】向科学边界求助",
        "006三体-【2007年】幽灵倒计时"};
    for (int i = 0; i < 47; ++i)
    {
        char name[WDAV_NAME_CAP], sub[WDAV_PATH_CAP];
        if (i < 4)
            snprintf(name, sizeof(name), "%s.wma", kTitles[i]);
        else
            snprintf(name, sizeof(name), "%03d三体-【2007年】第%d章.wma", i, i + 1);
        snprintf(sub, sizeof(sub), "/三体一/%s", name);
        sim_add_entry(sub, name, false);
    }
    sim_strip_self(dirPath);
    return s_entryN;
}
#else
/* ===== 响应解析收口（http/TLS 共用；2026-11-19 OpenWrt 兼容批）=====
 * 职责：头分隔（CRLF/LF）→ 状态码 → 401 scheme 诊断 → Content-Encoding 诊断 →
 *       chunked 去壳 → 条目扫描 → href 归一（挂载点相对）→ 自条目全表剥离 → 扩展名过滤。
 * 返回条目数（>=0）或负错误码。rbuf 由调用方分配/释放。 */
static int worker_parse_multistatus(char *rbuf, size_t rlen, const char *dirSnap)
{
    size_t headLen = 0;
    if (!webdav_find_head_end(rbuf, rlen, &headLen))
    {
        int sc0 = webdav_parse_response_head(rbuf, rlen, NULL);
        LOG_PRINTF("[wdav] no head end sc=%d rlen=%d\n", sc0, (int)rlen);
        return (sc0 == 401) ? -401 : -111;
    }

    int sc = webdav_parse_response_head(rbuf, headLen, NULL);
    if (sc == 401)
    {
        char scheme[32];
        int as = webdav_auth_scheme(rbuf, headLen, scheme, sizeof(scheme));
        LOG_PRINTF("[wdav] 401 auth scheme=%s\n", scheme[0] ? scheme : "(none)");
        return (as == 2) ? -402 : -401; /* Digest 明确不支持（可诊断出口） */
    }
    if (sc != 207)
    {
        LOG_PRINTF("[wdav] http sc=%d rlen=%d head=%.100s\n", sc, (int)rlen,
                   rlen ? rbuf : "(empty)");
        return -110;
    }
    {
        char ce[32];
        if (webdav_content_encoding(rbuf, headLen, ce, sizeof(ce)))
        {
            LOG_PRINTF("[wdav] content-encoding=%s unsupported\n", ce);
            return -117;
        }
    }

    char *body = rbuf + headLen;
    size_t bodyLen = rlen - headLen;
    if (webdav_head_is_chunked(rbuf, headLen))
    {
        size_t rawLen = bodyLen;
        bodyLen = webdav_dechunk_inplace(body, bodyLen);
        body[bodyLen] = 0;
        LOG_PRINTF("[wdav] dechunk %u -> %u\n", (unsigned)rawLen, (unsigned)bodyLen);
    }

    if (!s_entries)
    {
        s_entries = (WebDavEntry *)heap_caps_malloc(sizeof(WebDavEntry) * WDAV_MAX_ENTRIES,
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        s_entryCap = s_entries ? WDAV_MAX_ENTRIES : 0;
    }
    s_entryN = 0;
    s_truncated = false;
    WebDavScanner *sc2 = webdav_scanner_new(
        [](const WebDavEntry *e, void *user) {
            (void)user;
            if (s_entryN >= s_entryCap)
            {
                s_truncated = true;
                return;
            }
            WebDavEntry out = *e;
            char rel[WDAV_HREF_CAP + 128];
            if (webdav_href_to_rel(s_basePath, e->href, rel, sizeof(rel)) == 0 ||
                strlen(rel) >= sizeof(out.href))
            {
                s_truncated = true; /* href 超限：跳过（防半成品 URL） */
                return;
            }
            snprintf(out.href, sizeof(out.href), "%s", rel);
            s_entries[s_entryN++] = out;
        },
        nullptr);
    if (!sc2)
        return -109;
    webdav_scanner_feed(sc2, body, bodyLen);
    webdav_scanner_free(sc2);

    /* 自条目剥离（全表扫描；href 归一后与请求目录判等，防条目乱序/子路径挂载残留） */
    {
        int w = 0;
        for (int i = 0; i < s_entryN; ++i)
        {
            if (rel_eq(s_entries[i].href, dirSnap))
                continue;
            s_entries[w++] = s_entries[i];
        }
        s_entryN = w;
    }

    /* 设备端格式过滤（目录 + .mp3/.wma/.flac） */
    {
        int w = 0;
        for (int i = 0; i < s_entryN; ++i)
        {
            if (s_entries[i].isDir)
            {
                s_entries[w++] = s_entries[i];
                continue;
            }
            const char *ext = strrchr(s_entries[i].name, '.');
            if (ext && (strcasecmp(ext, ".mp3") == 0 || strcasecmp(ext, ".wma") == 0 ||
                        strcasecmp(ext, ".flac") == 0))
                s_entries[w++] = s_entries[i];
        }
        s_entryN = w;
    }
    return s_entryN;
}

/* ===== https PROPFIND（§9.6 v2.1） =====
 * 短命任务（16KB 栈/内部堆）+ WiFiClientSecure+setInsecure+setHandshakeTimeout(5s)。
 * 父 worker uiMillis 计 8s → vTaskDelete 强杀（lwip select 超时在本构建不可信，§11.1）。
 * N-5 强杀回收：fd 共享结构由父任务 close。水位门 N-4：创建任务后判内部堆 ≥44KB。
 * 返回值同 worker_propfind_impl。 */
struct TlsBrowseCtx
{
    char host[128];
    int port;
    char pathEnc[WDAV_PATH_CAP];
    char auth[200];
    char *rbuf;           /* 父分配，子回填 */
    size_t rbufCap;
    size_t *pRlen;        /* 父的 rlen 指针 */
    volatile int fd;      /* N-5：父强杀后 close */
    volatile bool done;
    int result;           /* worker_propfind_impl 返回码 */
    bool tooBig;          /* 413 */
};

static void tls_browse_task(void *param)
{
    TlsBrowseCtx *c = (TlsBrowseCtx *)param;
    WiFiClientSecure client;
    client.setInsecure(); /* §9.6：不校验证书（内网防嗅探，不防中间人） */
    client.setHandshakeTimeout(5000); /* 5s TLS 握手超时 */

    if (!client.connect(c->host, c->port))
    {
        c->result = -114; /* TLS 连接/证书失败 */
        c->done = true;
        return;
    }

    /* 发 PROPFIND（同 worker_propfind_impl 的请求格式）。
     * 任务栈仅 4096B（见 xTaskCreate）→ 请求缓冲走 static（TLS 浏览单飞，父任务 8s 强杀后复用） */
    static char req[WDAV_PATH_CAP + 256];
    int rl = snprintf(req, sizeof(req),
                      "PROPFIND %s HTTP/1.1\r\n"
                      "Host: %s:%d\r\n"
                      "%s"
                      "Depth: 1\r\n"
                      "Content-Length: 0\r\n"
                      "Connection: close\r\n\r\n",
                      c->pathEnc, c->host, c->port, c->auth);
    client.write((uint8_t *)req, rl);

    /* 收响应到 rbuf（父分配） */
    size_t total = 0;
    uint32_t t0 = millis();
    while (millis() - t0 < 8000 && total < c->rbufCap - 1)
    {
        int avail = client.available();
        if (avail > 0)
        {
            int rd = client.read((uint8_t *)(c->rbuf + total),
                                 min((int)(c->rbufCap - 1 - total), avail));
            if (rd > 0)
                total += rd;
        }
        else if (!client.connected())
            break;
        else
            vTaskDelay(pdMS_TO_TICKS(20));
    }
    c->rbuf[total < c->rbufCap ? total : c->rbufCap - 1] = 0;
    *c->pRlen = total;
    c->result = 0;
    c->done = true;
    /* client 析构=TLS 连接关闭+内存释放 */
    vTaskDelete(NULL);
}

static int worker_propfind_tls(const char *host, int port,
                               const char *pathEnc, const char *dirPath)
{
    /* 水位门（N-4：短命任务创建后判；此处用 44KB = 握手 40KB + 4KB 余量） */
    /* 由短命任务自查更准（父创建栈后子任务查）；父先查一个粗门 */
    if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < 40 * 1024)
    {
        LOG_PRINTLN("[wdav] https browse: int heap < 40KB pre-check fail");
        return -115;
    }

    char *rbuf = (char *)heap_caps_malloc(WDAV_RESP_CAP + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!rbuf)
        return -109;
    rbuf[0] = 0;
    size_t rlen = 0;

    TlsBrowseCtx ctx = {0};
    snprintf(ctx.host, sizeof(ctx.host), "%s", host);
    ctx.port = port;
    snprintf(ctx.pathEnc, sizeof(ctx.pathEnc), "%s", pathEnc);
    ctx.rbuf = rbuf;
    ctx.rbufCap = WDAV_RESP_CAP + 1;
    ctx.pRlen = &rlen;
    ctx.fd = -1;
    ctx.done = false;
    ctx.result = -1;
    ctx.tooBig = false;
    /* auth 由调用方（s_cfgUser/s_cfgPwd）拼装 */
    if (s_cfgUser[0])
    {
        char cred[128];
        snprintf(cred, sizeof(cred), "%s:%s", s_cfgUser, s_cfgPwd);
        static const char *B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        char raw[128]; int rli = snprintf(raw, sizeof(raw), "%s", cred);
        char enc[176]; int eo = 0;
        for (int i = 0; i < rli && eo + 4 < (int)sizeof(enc); i += 3)
        {
            int b0 = raw[i], b1 = (i + 1 < rli) ? raw[i + 1] : 0, b2 = (i + 2 < rli) ? raw[i + 2] : 0;
            enc[eo++] = B64[b0 >> 2];
            enc[eo++] = B64[((b0 & 3) << 4) | (b1 >> 4)];
            enc[eo++] = (i + 1 < rli) ? B64[((b1 & 15) << 2) | (b2 >> 6)] : '=';
            enc[eo++] = (i + 2 < rli) ? B64[b2 & 63] : '=';
        }
        enc[eo] = 0;
        snprintf(ctx.auth, sizeof(ctx.auth), "Authorization: Basic %s\r\n", enc);
    }
    else
        ctx.auth[0] = 0;

    /* 创建短命任务（4096B 栈/内部堆；大缓冲一律 static/父分配，防爆栈） */
    TaskHandle_t tlsTask = NULL;
    if (xTaskCreate(tls_browse_task, "wdTls", 4096, &ctx, tskIDLE_PRIORITY + 2, &tlsTask) != pdPASS)
    {
        heap_caps_free(rbuf);
        return -115; /* 任务创建失败=内存不足 */
    }

    /* 父任务 8s 超时 → vTaskDelete 强杀（lwip select 不可信） */
    uint32_t t0 = uiMillis();
    while (!ctx.done && uiMillis() - t0 < 8000)
        vTaskDelay(pdMS_TO_TICKS(50));

    if (!ctx.done)
    {
        /* N-5 强杀：fd 由父 close（子正阻塞在 mbedtls recv） */
        if (ctx.fd >= 0)
            close(ctx.fd);
        vTaskDelete(tlsTask);
        LOG_PRINTLN("[wdav] TLS browse timeout (8s) -> killed");
        heap_caps_free(rbuf);
        return -114; /* 超时按连接失败处理 */
    }

    int rc = ctx.result;
    if (rc == 0)
        rc = worker_parse_multistatus(rbuf, rlen, dirPath); /* http/TLS 共用收口 */
    heap_caps_free(rbuf);
    return rc;
}

/* 非阻塞 HTTP PROPFIND（worker 上下文；§9a 短轮询）：
 * 返回 0=成功（条目已入 s_entries），负=错误码。 */
static int worker_propfind_impl(const char *dirPath)
{
    if (!s_cfgUrl[0])
        return -100; /* 未配置 */
    if (!s_cfgDerived)
        cfgDerive();

    /* 2026-11-19：请求路径 = basePath + dirPath（挂载点相对，单斜杠连接）。
     * 原实现 cfgUrl(尾'/')+dirPath(头'/') 产生 "//dav/"——alist 实测 405（R2b）。 */
    char host[128];
    int port = (strncmp(s_origin, "https://", 8) == 0) ? 443 : 80; /* 无显式端口时按 scheme */
    static char pathEnc[WDAV_PATH_CAP]; /* worker 单例：大数组出栈防溢出（P1-3） */
    static char reqPath[WDAV_PATH_CAP];
    {
        if (webdav_rel_to_reqpath(s_basePath, dirPath ? dirPath : "", reqPath,
                                  sizeof(reqPath)) == 0)
            return -101;
        if (webdav_url_encode_path(reqPath, pathEnc, sizeof(pathEnc)) == 0)
            return -101;
        const char *p = strstr(s_origin, "://");
        if (!p)
            return -102;
        p += 3;
        const char *colon = strchr(p, ':');
        if (colon)
        {
            size_t hl = colon - p;
            if (hl >= sizeof(host)) return -103;
            memcpy(host, p, hl);
            host[hl] = 0;
            port = atoi(colon + 1);
        }
        else
        {
            snprintf(host, sizeof(host), "%s", p);
        }
    }

    /* v3.6 §9.6：https 检测 → TLS 分支（短命任务 + 水位门 + 8s vTaskDelete 兜底） */
    bool isHttps = (strncmp(s_origin, "https://", 8) == 0);
    if (isHttps)
    {
        /* N-4 水位门（在短命任务创建后判，此处仅播放中拦截） */
        if (netradio_ext_active())
        {
            LOG_PRINTLN("[wdav] https browse blocked: session active (dual-TLS OOM)");
            return -115;
        }
        /* N-11 备选：短命任务 + 16KB 栈（内部堆） + WiFiClientSecure+setInsecure */
        return worker_propfind_tls(host, port, pathEnc, dirPath);
    }

    /* v3.6 WiFi 就绪等待：冷启动时 ext_enter 发起 WiFi 连接，worker 不等它就绪
     * 就 connect → EHOSTUNREACH（真机实锤 rc=-106）。等 WL_CONNECTED 最多 30s。
     * §14：阶段文本实时回写 UI（弱网 30s 全程可见进度）。
     * 2026-11-02：ext 态 netRadioTask 已停泊、无人驱动 wifiMachine → 原来首条凭据
     * 连不上只能干等 30s。改为本循环自行轮换：从共享「上次成功」起步，终态断开
     * 事件（AP 不在/密码错）1.5s 内换下一条，30s 预算内可把全部凭据轮若干遍。 */
    if (WiFi.status() != WL_CONNECTED)
    {
        LOG_PRINTLN("[wdav] waiting for WiFi...");
        uint32_t wifiT0 = uiMillis();
        uint8_t wn = wifiStoreCount();
        uint8_t widx = wn ? (uint8_t)(wifiStoreLastGood() % wn) : 0;
        bool wStarted = false;
        uint32_t wAttemptAt = 0;
        uint32_t wEnterAt = uiMillis();
        while (WiFi.status() != WL_CONNECTED && uiMillis() - wifiT0 < 30000)
        {
            snprintf((char *)s_phaseTxt, sizeof(s_phaseTxt), "连接WiFi中... %lus",
                     (unsigned long)((uiMillis() - wifiT0) / 1000));
            uint32_t wNow = uiMillis();
            if (!wStarted)
            {
                /* 2026-11-02 互审 P2-4：EXT_ENTER 已先发起一次连接，先给它 3s / 一次
                 * 终态事件的机会（避免 worker 立刻 disconnect 重来）；超时或已失败才接管。 */
                uint32_t etm = wifiRetryLastTerminalMs();
                bool extFailed = (etm && (int32_t)(etm - wEnterAt) >= 0 &&
                                  wrFailFastDue(etm, wNow, WR_FAILFAST_HOLD_MS));
                if (wn && (extFailed || wNow - wEnterAt >= 3000) &&
                    wifiCredsBeginAt(widx))
                {
                    wStarted = true;
                    wAttemptAt = wNow;
                }
            }
            else
            {
                uint32_t tm = wifiRetryLastTerminalMs();
                bool terminal = wrFailFastDueSince(tm, wAttemptAt, wNow,
                                                   WR_FAILFAST_SETTLE_MS, WR_FAILFAST_HOLD_MS);
                if (terminal && wn)
                {
                    widx = (uint8_t)((widx + 1) % wn);
                    LOG_PRINTF("[wdav] wifi fast-fail -> cred[%u] (reason=%u)\n",
                                  (unsigned)widx, (unsigned)wifiRetryLastTerminalReason());
                    if (wifiCredsBeginAt(widx))
                        wAttemptAt = wNow;
                }
            }
            vTaskDelay(pdMS_TO_TICKS(200));
        }
        if (WiFi.status() != WL_CONNECTED)
        {
            LOG_PRINTLN("[wdav] WiFi not connected after 30s, aborting");
            snprintf((char *)s_phaseTxt, sizeof(s_phaseTxt), "WiFi 连接超时");
            return -116; /* WiFi 超时 */
        }
        if (wStarted)
            wifiStoreSetLastGood(widx); /* 本次轮换中连上的那条 */
        LOG_PRINTLN("[wdav] WiFi ready");
    }
    snprintf((char *)s_phaseTxt, sizeof(s_phaseTxt), "连接服务器...");

    /* 非阻塞连接+短轮询（§9a） */
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -104;
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    {
        char ip[64];
        /* host 支持点分 IP（门户建议填 IP）；域名走 DNS（单独预算，§3.1-vii） */
        struct hostent *he = gethostbyname(host);
        if (!he || !he->h_addr_list[0])
        {
            LOG_PRINTF("[wdav] DNS FAIL host=%s\n", host);
            close(fd);
            return -105; /* DNS 失败：提示改填 IP */
        }
        snprintf(ip, sizeof(ip), "%s", inet_ntoa(*(struct in_addr *)he->h_addr_list[0]));
        LOG_PRINTF("[wdav] connect host=%s -> ip=%s port=%d dir=%s\n", host, ip, port, dirPath);
        inet_pton(AF_INET, ip, &sa.sin_addr);
    }

    /* O_NONBLOCK connect 短轮询 3s */
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int rc = connect(fd, (struct sockaddr *)&sa, sizeof(sa));
    LOG_PRINTF("[wdav] connect rc=%d errno=%d(%s) ip=%s port=%d\n",
                  rc, errno, strerror(errno), inet_ntoa(sa.sin_addr), port);
    if (rc < 0 && errno != EINPROGRESS)
    {
        close(fd);
        return -106;
    }
    if (rc < 0)
    {
        /* 重入 connect 判 EISCONN（netTcpProbeUrl 同款；lwip SO_ERROR 在连接
         * 进行中即返 0，首轮误判已连 → write ENOTCONN，真机 rc=-108 实证） */
        uint32_t t0 = uiMillis();
        bool conn = false;
        while (uiMillis() - t0 < 3000)
        {
            if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) == 0 ||
                errno == EISCONN)
            {
                conn = true;
                break;
            }
            if (errno != EINPROGRESS && errno != EALREADY)
                break;
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        if (!conn)
        {
            close(fd);
            return -107;
        }
    }

    /* Basic Auth */
    char auth[160] = "";
    if (s_cfgUser[0])
    {
        char cred[110];
        snprintf(cred, sizeof(cred), "%s:%s", s_cfgUser, s_cfgPwd);
        /* 标准库 b64：手写（避免引 mbedtls base64 头） */
        static const char *B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        char raw[80];
        int rl = snprintf(raw, sizeof(raw), "%s", cred);
        char enc[120];
        int eo = 0;
        for (int i = 0; i < rl; i += 3)
        {
            int b0 = raw[i], b1 = (i + 1 < rl) ? raw[i + 1] : 0, b2 = (i + 2 < rl) ? raw[i + 2] : 0;
            enc[eo++] = B64[b0 >> 2];
            enc[eo++] = B64[((b0 & 3) << 4) | (b1 >> 4)];
            enc[eo++] = (i + 1 < rl) ? B64[((b1 & 15) << 2) | (b2 >> 6)] : '=';
            enc[eo++] = (i + 2 < rl) ? B64[b2 & 63] : '=';
        }
        enc[eo] = 0;
        snprintf(auth, sizeof(auth), "Authorization: Basic %s\r\n", enc);
    }

    static char req[WDAV_PATH_CAP + 256]; /* 长中文路径 PROPFIND 请求行（worker 单例） */
    int rl = snprintf(req, sizeof(req),
                      "PROPFIND %s HTTP/1.1\r\n"
                      "Host: %s:%d\r\n"
                      "%s"
                      "Depth: 1\r\n"
                      "Content-Length: 0\r\n"
                      "Connection: close\r\n\r\n",
                      pathEnc, host, port, auth);
    /* 发送（短轮询写） */
    uint32_t t0 = uiMillis();
    int sent = 0;
    while (sent < rl && millis() - t0 < 2000)
    {
        int w = write(fd, req + sent, rl - sent);
        if (w > 0)
            sent += w;
        else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK)
            break;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (sent < rl)
    {
        close(fd);
        return -108;
    }

    /* 收响应（头+体，短轮询 8s 上限；头解析出 Content-Length 或读到关连接）
     * +1：strstr/head 解析按 C 字符串走，必须留 NUL（原实现无终止符，越界读到堆外） */
    char *rbuf = (char *)heap_caps_malloc(WDAV_RESP_CAP + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!rbuf)
    {
        close(fd);
        return -109;
    }
    rbuf[0] = 0;
    size_t rlen = 0;
    bool headDone = false;
    long bodyNeed = -1;
    t0 = millis();
    while (uiMillis() - t0 < 8000)
    {
        char tmp[2048];
        int r = read(fd, tmp, sizeof(tmp));
        if (r > 0)
        {
            if (rlen + r < WDAV_RESP_CAP)
            {
                memcpy(rbuf + rlen, tmp, r);
                rlen += r;
                rbuf[rlen] = 0;
            }
            if (!headDone)
            {
                size_t hl = 0;
                if (webdav_find_head_end(rbuf, rlen, &hl)) /* 兼容 CRLF/LF */
                {
                    headDone = true;
                    long cl = -1;
                    webdav_parse_response_head(rbuf, hl, &cl);
                    bodyNeed = cl; /* -1=读到关连接 */
                    if (cl >= 0)
                        bodyNeed = (long)hl + cl;
                }
            }
            if (headDone && bodyNeed >= 0 && (long)rlen >= bodyNeed)
                break;
            if (headDone && bodyNeed < 0)
            {
                /* Connection: close 形态——读到位即止由关连接判定，这里给 1s 静默窗 */
            }
        }
        else if (r == 0)
        {
            break; /* 对端关闭 */
        }
        else if (errno != EAGAIN && errno != EWOULDBLOCK)
        {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    close(fd);

    /* 解析收口（http/TLS 共用：状态码/401/CE/chunked/条目/href 归一/自条目/过滤） */
    int prc = worker_parse_multistatus(rbuf, rlen, dirPath);
    heap_caps_free(rbuf);
    return prc;
}
#endif /* !SIM_BUILD */

/* 包装：失败路径打印错误码（浏览路径允许错误级打印；不进解码循环） */
static int worker_propfind(const char *dirPath)
{
    int rc = worker_propfind_impl(dirPath);
#ifdef SIM_BUILD
    fprintf(stderr, "[wdav] propfind rc=%d entries=%d dir=%s\n", rc, s_entryN, dirPath);
#else
    LOG_PRINTF("[wdav] propfind rc=%d entries=%d dir=%s\n", rc, s_entryN, dirPath);
#endif
    wdav_heap_probe("list-done"); /* 诊断：列表下发/条目数组写入后 */
    return rc;
}

/* URL 拼接：entry.href（挂载点相对、percent-decoded UTF-8）→ 完整播放 URL。
 * 2026-11-19：origin + basePath + href（单斜杠），再只对 path 段 percent-encode。
 * 原实现 cfgUrl+href 在子路径挂载下双前缀（alist /dav → /dav/dav/...）。 */
static void build_full_url(const char *dirHref, const WebDavEntry *e, char *out, size_t cap)
{
    (void)dirHref;
    char req[WDAV_HREF_CAP + 128], enc[WDAV_PATH_CAP]; /* enc 需容纳 UTF-8 最坏 3× */
    if (webdav_rel_to_reqpath(s_basePath, e->href, req, sizeof(req)) == 0 ||
        webdav_url_encode_path(req, enc, sizeof(enc)) == 0)
    {
        /* 放不下（超 2047B）：宁可不播不可发坏请求 */
        out[0] = 0;
        return;
    }
    snprintf(out, cap, "%s%s", s_origin, enc);
}

#ifdef SIM_BUILD
/* sim 形态：worker 不启动（FreeRTOS 不入 sim 链）；UI 流程由 tickTimer 驱动 */
static void worker_loop(void *) __attribute__((unused));
static bool worker_kick() __attribute__((unused));
static void worker_loop(void *arg) { (void)arg; }
static bool worker_kick()
{
    /* sim：同步跑假体 PROPFIND，让场景帧内就有条目（真机走独立任务 100ms 轮询）。
     * §14：与真机同账回写 phaseTxt/failRc（wdavfail 场景出失败态图）；
     * v1.1 与真机同构：快照路径（§8 R2）+ gen++（页面刷新判据） */
    if (s_wcmd == WCMD_LOAD_DIR)
    {
        snprintf((char *)s_loadSnap, sizeof(s_loadSnap), "%s", s_pendingPath);
        s_busyReq = true;
        s_loadFailRc = 0;
        snprintf((char *)s_phaseTxt, sizeof(s_phaseTxt), "加载目录...");
        int rc = worker_propfind_impl(s_loadSnap);
        s_busyReq = false;
        if (rc < 0)
        {
            s_loadFailRc = rc;
            snprintf((char *)s_phaseTxt, sizeof(s_phaseTxt), "加载失败 (%d)", rc);
        }
        else
        {
            snprintf(s_curDir, sizeof(s_curDir), "%s", s_loadSnap);
        }
        s_wcmd = WCMD_NONE;
        s_gen++;
        s_refreshReq = true;
    }
    return true;
}
static void start_next(void) {} /* sim：不真播 */
#else
/* 重投下一首（worker 上下文共用；cur 已由调用方前进）。
 * 复审❌-A：原提交实现体丢失（自递归=一调即爆栈），本版填回。 */
static void start_next(void)
{
    char url[WDAV_PATH_CAP];
    build_full_url(s_curDir, &s_entries[s_cur], url, sizeof(url));
    if (!url[0])
    {
        LOG_PRINTF("[wdav] start_next REJECT url-over-limit cur=%d\n", s_cur); /* §12 诊断 */
        return; /* 编码超限拒发（空 URL 由 play_ext 拒收兜底） */
    }
    netradio_ext_set_auth(s_cfgUser, s_cfgPwd); /* P0-1 */
    netradio_cmd_play_ext_ex(url, s_entries[s_cur].name, NET_EXT_TAG_WEBDAV);
    LOG_PRINTF("[wdav] start_next posted cur=%d\n", s_cur); /* §12 诊断 */
    s_selfCheckMs = uiMillis();
    s_wws = WWS_PENDING;
}

/* worker 主循环 */
static void worker_loop(void *)
{
    LOG_PRINTF("[wdav] worker up\n"); /* 诊断：任务确认运行 */
    uint32_t idleMs = uiMillis();
    for (;;)
    {
        /* 命令（v1.1 §8 R2/R3：取令牌持锁快照路径+维持 busy；latest-wins 槽原子消费） */
        uint8_t cmd = s_wcmd;
        if (cmd != WCMD_NONE)
        {
            RC_LOCK();
            s_wcmd = WCMD_NONE;
            RC_UNLOCK();
            if (cmd == WCMD_QUIT)
            {
                RC_LOCK();
                s_wws = WWS_IDLE;
                s_cur = -1;
                s_stopByUser = false;
                RC_UNLOCK();
                /* 互审 P1-E1：补发幂等 stop——收口「worker start_next 在途 vs 离页
                 * STOP 队列逆序 → 无页僵尸声源」竞态（worker 是最后投递方，QUIT
                 * 消费后再停保证 STOP 落在它自投的任何 PLAY_EXT 之后） */
                netradio_cmd_stop();
                idleMs = uiMillis();
                /* 自灭交由下方统一空闲判定（v1.1 §6.3：页未开+空闲 30s；
                 * 顺带根治既有「QUIT 等待被新命令打断后永生」缺口） */
                continue;
            }
            if (cmd == WCMD_LOAD_DIR)
            {
                RC_LOCK();
                snprintf((char *)s_loadSnap, sizeof(s_loadSnap), "%s", s_pendingPath); /* §8 R2 */
                s_busyReq = true; /* 签发方已预置（R3），此处维持（防 A 完成→B 排队间隙漏挡） */
                RC_UNLOCK();
                s_loadFailRc = 0;
                snprintf((char *)s_phaseTxt, sizeof(s_phaseTxt), "加载目录...");
                int rc = worker_propfind(s_loadSnap); /* 网络全程不持锁（busy=true 挡 RC 读） */
                RC_LOCK();
                s_busyReq = false;
                if (rc < 0)
                {
                    s_loadFailRc = rc; /* §14：失败码→UI 显失败原因+短按重试 */
                    snprintf((char *)s_phaseTxt, sizeof(s_phaseTxt), "加载失败 (%d)", rc);
                }
                else
                {
                    snprintf(s_curDir, sizeof(s_curDir), "%s", s_loadSnap); /* §8 R2：写回用快照 */
                }
                s_gen++; /* 浏览代数：成功失败都 +1（页面 gen 变化即重拉） */
                s_refreshReq = true; /* LVGL 重建列表 */
                RC_UNLOCK();
                { /* §12：栈水位一次性观测（12KB 涨幅决策依据） */
                    static bool s_wmDone = false;
                    if (!s_wmDone)
                    {
                        s_wmDone = true;
                        LOG_PRINTF("[wdav] wm: worker HWM=%uB of 12288\n",
                                      (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)));
                    }
                }
                idleMs = uiMillis();
            }
        }

        /* 统一空闲自灭（v1.1 §6.3）：页未开+队空闲+无命令持续 30s → 自灭。
         * 覆盖①RC/设备浏览后页未开（RC 浏览不长期占 12KB 任务）②QUIT 打断后
         * 重回空闲两条路径；页活跃或 PENDING/PLAYING 永不自灭（设备行为零变化）。 */
        if (cmd == WCMD_NONE && s_wws == WWS_IDLE && s_scr == NULL)
        {
            if (uiMillis() - idleMs >= 30000)
            {
                RC_LOCK();
                /* 临删前最后复查（互审 P2-E2 同款）：命令/状态/页面任一复活即放弃 */
                if (s_wcmd != WCMD_NONE || s_wws != WWS_IDLE || s_scr != NULL)
                {
                    RC_UNLOCK();
                    continue;
                }
                s_worker = NULL; /* kick↔自灭同锁收口（§8 P1-3）：此后 kick 必然重建 */
                void *stk = s_workerStack;
                s_workerStack = NULL;
                RC_UNLOCK();
                /* §12：栈缓冲归还（12KB 内部 RAM，重进页 worker_kick 再分配）；
                 * free→自删顺序沿用既有 QUIT 序列（其间仅余打印+删除数条指令） */
                heap_caps_free(stk);
                LOG_PRINTF("[wdav] worker down (idle)\n"); /* 验收观测点（§10.4-1） */
                vTaskDelete(NULL);
                return;
            }
        }
        else
            idleMs = uiMillis();

        /* 连播四态机（终态驱动） */
        switch (s_wws)
        {
        case WWS_IDLE:
            idleMs = uiMillis();
            break;
        case WWS_PENDING:
            /* 起播自检（2s）：owner==WEBDAV 才算起播成功（复审 N-2） */
            if (uiMillis() - s_selfCheckMs > 2000)
            {
                if (netradio_ext_active() && netradio_ext_owner() == NET_EXT_TAG_WEBDAV)
                {
                    s_wws = WWS_PLAYING;
                    s_playStateDirty = true;
                    s_failStreak = 0; /* 连播成功复位（审查缺陷6：原仅手动起播清零） */
                    s_stallRetried = 0;
                    s_lastPlaySec = -1;
                    s_playSecStallMs = uiMillis();
                    s_pendRetry = 0;
                }
                else if (s_pendRetry < 2 && s_failStreak < 5 && !s_stopByUser &&
                         s_cur >= 0 && s_cur + 1 <= s_entryN)
                {
                    /* §12 互审 B1 兜底：自检失败可能是 [终态→collect 60ms→本 worker
                     * start_next→EXT_ENTER/PLAY_EXT] 死信竞态（任务按陈旧快照退栈，
                     * 命令成孤儿）——限次重投把静默丢变成前进；ext_enter 懒启动幂等，
                     * 任务已真死则重建后消费。s_pendRetry 成功起播清零。 */
                    s_pendRetry++;
                    LOG_PRINTF("[wdav] pend self-check fail, retry %d cur=%d\n",
                                  (int)s_pendRetry, s_cur); /* §12 诊断 */
                    s_failStreak++;
                    s_selfCheckMs = uiMillis();
                    start_next();
                }
                else
                {
                    s_pendRetry = 0;
                    s_wws = WWS_IDLE;
                    s_cur = -1;
                    s_playStateDirty = true;
                }
            }
            break;
        case WWS_PLAYING:
        {
            int reason = 0;
            if (netradio_ext_ended_consume_tag(NET_EXT_TAG_WEBDAV, &reason))
            {
                s_playStateDirty = true;
                NetRadioStatus st;
                netradio_get_status(&st);
                /* §12 诊断：终态消费全景（低频事件，常驻） */
                LOG_PRINTF("[wdav] term reason=%d eof=%d cur=%d n=%d stopByUser=%d dur=%u ps=%ld streak=%u\n",
                              reason,
                              (int)((reason == EXT_END_EOF) ||
                                    ((reason == EXT_END_DECODE_FAIL || reason == EXT_END_STALL) &&
                                     st.extDurSec >= 5 && st.playSeconds + 3 >= (int)st.extDurSec)),
                              s_cur, s_entryN, (int)s_stopByUser,
                              (unsigned)st.extDurSec, (long)st.playSeconds,
                              (unsigned)s_failStreak);
                bool endedEof = (reason == EXT_END_EOF) ||
                                ((reason == EXT_END_DECODE_FAIL || reason == EXT_END_STALL) &&
                                 st.extDurSec >= 5 && st.playSeconds + 3 >= (int)st.extDurSec);
                if (s_stopByUser)
                {
                    /* 离页/用户停：不推进（复审 C 节） */
                    s_wws = WWS_IDLE;
                    s_cur = -1;
                    s_stopByUser = false;
                }
                else if (endedEof && s_cur >= 0 && s_cur + 1 < s_entryN &&
                         !s_entries[s_cur + 1].isDir)
                {
                    s_cur++; /* 续播下一首 */
                    start_next();
                }
                else if (reason == EXT_END_CONNECT_FAIL)
                {
                    /* CONNECT_FAIL：报错跳下一首（复审❌-D；原落 else 停队） */
                    s_failStreak++;
                    s_stallRetried = 0;
                    if (s_failStreak < 5 && s_cur >= 0 && s_cur + 1 < s_entryN &&
                        !s_entries[s_cur + 1].isDir)
                    {
                        s_cur++;
                        start_next();
                    }
                    else
                    {
                        s_wws = WWS_IDLE;
                        s_cur = -1;
                    }
                }
                else if (reason == EXT_END_SUPERSEDED)
                {
                    s_wws = WWS_IDLE; /* 被他源接管：停队 */
                    s_cur = -1;
                }
                else if (endedEof)
                {
                    s_wws = WWS_IDLE; /* 队尾 */
                    s_cur = -1;
                }
                else if (reason == EXT_END_STALL && !s_stallRetried && s_cur >= 0)
                {
                    /* STALL 重试 1 次（复审❌-D：s_stallRetried 原为零消费死变量） */
                    s_stallRetried = 1;
                    start_next();
                }
                else if (reason == EXT_END_DECODE_FAIL ||
                         (reason == EXT_END_STALL && s_stallRetried))
                {
                    /* 失败跳下一首（重试后再 STALL 视同失败；dur==0 路径由退化兜底层） */
                    s_failStreak++;
                    s_stallRetried = 0;
                    if (s_failStreak < 5 && s_cur >= 0 && s_cur + 1 < s_entryN &&
                        !s_entries[s_cur + 1].isDir)
                    {
                        s_cur++;
                        start_next();
                    }
                    else
                    {
                        s_wws = WWS_IDLE;
                        s_cur = -1;
                    }
                }
                else
                {
                    s_wws = WWS_IDLE;
                    s_cur = -1;
                }
            }
            else if (s_cur >= 0)
            {
                /* 兜底层（复审 N-3）：
                 * a) dur>0：dur+20s 无终态 → 强停；
                 * b) dur==0（审查缺陷6：WMADecoder 未上报/头缺省）：playSeconds 连续
                 *    90s 不增长 → 会话已非 WEBDAV（被他人收尸）则停队；仍是自己则
                 *    判死前进（近尾判据失效的退化路径，否则一首唱完永远卡 PLAYING）。 */
                NetRadioStatus st;
                netradio_get_status(&st);
                if (st.extDurSec > 0 && st.playSeconds > (int)st.extDurSec + 20)
                {
                    netradio_cmd_stop();
                    s_wws = WWS_IDLE;
                    s_cur = -1;
                    s_playStateDirty = true;
                }
                else if (st.extDurSec == 0)
                {
                    if (st.playState == NP_PAUSED)
                    {
                        /* 暂停不计秒（NetRadio.h:49）：挂起停滞判死，防暂停 >90s 被误杀
                         * （§10.5；仅豁免判死，终态消费分支照常）。恢复后 playSeconds
                         * 变化自然重置锚点 */
                        s_playSecStallMs = uiMillis();
                    }
                    else if (st.playSeconds != s_lastPlaySec)
                    {
                        s_lastPlaySec = st.playSeconds;
                        s_playSecStallMs = uiMillis();
                    }
                    else if (uiMillis() - s_playSecStallMs > 90000)
                    {
                        bool mine = netradio_ext_active() &&
                                    netradio_ext_owner() == NET_EXT_TAG_WEBDAV;
                        if (!mine || s_failStreak >= 5)
                        { /* 会话已被他人收尸/连败：停队 */
                            netradio_cmd_stop();
                            s_wws = WWS_IDLE;
                            s_cur = -1;
                            s_playStateDirty = true;
                        }
                        else if (s_cur + 1 < s_entryN && !s_entries[s_cur + 1].isDir)
                        { /* 判死前进 */
                            netradio_cmd_stop();
                            s_cur++;
                            s_failStreak++;
                            start_next();
                        }
                        else
                        {
                            netradio_cmd_stop();
                            s_wws = WWS_IDLE;
                            s_cur = -1;
                            s_playStateDirty = true;
                        }
                    }
                }
            }
            break;
        }
        default:
            break;
        }

        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

static bool worker_kick()
{
    /* kick↔自灭同锁收口（v1.1 §8 互审 P1-3）：判活/建任务与自灭的 NULL 发布原子交错。
     * 返回 false=工人建不起来（真机 2.26.17 实锤：FM 在播+堆碎片 largest=3KB 时
     * 12KB 内部栈 malloc 必败——旧版静默失败=命令槽永久 busy/页面永卡加载中；
     * 调用方必须据此回滚，先 kick 后落状态的次序保证零状态污染）。 */
    RC_LOCK();
    if (!s_worker)
    {
        if (!s_workerStack)
        {
            /* §12：8192→12288——真机弱信号错误路径 canary 实证 8KB 仍爆
             * （propfind 错误打印/重试栈深 + 诊断 printf 叠加；2026-10-31 用户
             * 「弱信号死机」同型）。按需 malloc 减常驻；空闲自灭时释放归还 */
            s_workerStack = (StackType_t *)heap_caps_malloc(12288, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            if (!s_workerStack)
            {
                /* 内部碎片态兜底（2026-11-15 真机实锤：空闲态 largest=12276<12288
                 * → kick 必败 → WebDAV 全功能瘫痪恒回 -109）。worker 无 flash/NVS
                 * 写、无 ISR（worker_loop 1019-1320 零写路径已核），PSRAM 栈安全
                 * ——2.25.14「非中断/不写 flash 任务栈迁 PSRAM」用户拍板先例。 */
                s_workerStack = (StackType_t *)heap_caps_malloc(12288, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                LOG_PRINTLN(s_workerStack ? "[wdav] stack fallback: psram" : "[wdav] stack alloc FAIL both");
            }
        }
        if (s_workerStack)
        {
            /* usStackDepth 单位=StackType_t=uint8_t（Xtensa）：12288=12KB 字节 */
            s_worker = xTaskCreateStaticPinnedToCore(worker_loop, "wdavui", 12288,
                                                     NULL, 1, s_workerStack, &s_workerTcb, 0);
        }
    }
    bool ok = (s_worker != NULL);
    RC_UNLOCK();
    LOG_PRINTF("[wdav] kick: task=%p stack=%p ok=%d\n", (void *)s_worker, (void *)s_workerStack, (int)ok);
    return ok;
}
#endif /* !SIM_BUILD（worker 区整体） */

/* ================= LVGL UI ================= */

/* s_scr 声明见 RC 桥状态区（worker 空闲自灭判据需前移引用） */
static lv_obj_t *s_titleLbl = NULL;
static lv_obj_t *s_listCont = NULL;  /* 行容器 */
static lv_obj_t *s_rowLbls[WDAV_MAX_ROWS];
static lv_obj_t *s_playOvl = NULL;   /* 播放覆盖层 */
static lv_obj_t *s_ovlName = NULL;
static lv_obj_t *s_ovlInfo = NULL;
/* 播放覆盖层皮肤（0..5 = m1..m6，见 docs/播放界面六皮肤方案.md；默认 m3 霓虹频谱=
 * 2026-10-31 用户 sim 出图后定稿；NVS webdav/pskin 记忆，sim 场景经 setter 注入） */
static uint8_t s_playSkin = WDPS_IPOD;

static void ui_play_overlay(bool show); /* 前置声明（换肤重建用） */
static void ui_refresh_play(void);

/* 频谱快刷 timer（30ms；只动柱高） */
static lv_timer_t *s_specTimer = NULL;
static void specTimerCb(lv_timer_t *t)
{
    (void)t;
    if (!s_playOvl)
        return;
    uint8_t pst = WDPST_CONNECTING;
    if (s_wws == WWS_PLAYING)
    {
        NetRadioStatus st;
        netradio_get_status(&st);
        pst = (st.playState == NP_PAUSED) ? WDPST_PAUSED : WDPST_PLAYING;
    }
    wdps_refresh_spectrum(pst); /* 无柱皮肤内部空转 */
}

void webdavui_set_play_skin(uint8_t skin)
{
    if (skin >= WDPS_COUNT)
        skin = WDPS_SILVER;
    s_playSkin = skin;
#ifndef SIM_BUILD
    {
        Preferences p;
        if (p.begin("webdav", false)) /* 写：与 cfg 同域（NVS 域 webdav） */
        {
            p.putUChar("pskin", skin);
            p.end();
        }
    }
#endif
    /* 播放中即换肤：重建覆盖层 */
    if (s_playOvl)
    {
        ui_play_overlay(false);
        ui_play_overlay(true);
        ui_refresh_play();
    }
}

uint8_t webdavui_get_play_skin(void)
{
    return s_playSkin;
}
static lv_timer_t *s_tickTimer = NULL;

/* 音量弹层（§10.3-2，模态：开启期旋转/短按归弹层，长按仍=回主页） */
static lv_obj_t *s_volOvl = NULL;
static lv_obj_t *s_volVal = NULL;
static uint32_t s_volReleaseMs = 0;  /* 松开时刻（0=按住中/未开），1s 后自动关 */
static lv_obj_t *h_spin = NULL;      /* §14 加载转圈符号句柄 */
static lv_timer_t *s_spinTimer = NULL; /* 转圈专用 50ms 定时器（20fps 平滑自转） */
static int s_spinDeg = 0;              /* 当前旋转角（0.1° 单位） */

/* 2026-11-11 用户报「刷新图标绕圈跑」根修：
 * ① transform_rotation 默认 pivot=(0,0)=左上角 → 绕对象左上角公转；显式设 50%/50%。
 * ② 原 300ms tick 一次 90° 跳变 → 卡顿；独立 50ms 定时器 18°/拍（1s/圈，20fps）。
 * 定时器随 h_spin 生命周期：ui_rebuild_list 清理时删除，回调发现句柄失效也自灭。 */
static void spinTimerCb(lv_timer_t *t)
{
    if (!h_spin)
    {
        lv_timer_delete(t);
        if (s_spinTimer == t)
            s_spinTimer = NULL;
        return;
    }
    s_spinDeg = (s_spinDeg + 180) % 3600;
    lv_obj_set_style_transform_rotation(h_spin, s_spinDeg, 0);
}

/* §14 rc→原因文案（worker 返回码表；弱网常见前置） */
static const char *wdav_rc_txt(int rc)
{
    switch (rc)
    {
    case -105: return "域名解析失败（建议填 IP）";
    case -107: return "连接服务器超时";
    case -108: return "请求发送失败";
    case -110: return "服务器响应异常";
    case -401: return "用户名或密码错误";
    case -402: return "服务器要求 Digest 认证，暂不支持";
    case -117: return "服务器响应被压缩，暂不支持";
    case -116: return "WiFi 连接超时";
    case -102: return "未配置或配置无效";
    case -109: return "内存不足";
    default:   return "网络异常";
    }
}


/* ================= UI 构建/刷新 ================= */

/* 标题：分类态恒「定阅播放」；文件态显示当前目录末段（方位感，§10.2 通用条）。
 * 零拷贝取末段（临时截断+恢复）：不落 2KB 级缓冲——LVGL 任务 12KB 栈有金丝雀前科，
 * go_parent_dir 的 tmp[2048] 调进来会嵌套叠 4KB */
static void ui_update_title()
{
    if (!s_titleLbl)
        return;
    if (s_state == WD_FILES && s_curDir[0])
    {
        size_t len = strlen(s_curDir);
        while (len > 0 && s_curDir[len - 1] == '/')
            len--; /* 去尾斜杠（原地，不拷贝） */
        if (len == 0)
        {
            lv_label_set_text(s_titleLbl, "定阅播放");
            return;
        }
        char *end = s_curDir + len; /* 非常量：临时截断需写回 */
        const char *seg = end;
        while (seg > s_curDir && seg[-1] != '/')
            seg--; /* 末段起点（[seg, end)） */
        char saved = *end;
        *end = 0; /* 临时截断（lv_label_set_text 内部拷贝，恢复安全） */
        lv_label_set_text(s_titleLbl, seg);
        uiFontNoteMissing(seg, uiFontBody()); /* 缺字上报 */
        *end = saved;
    }
    else
        lv_label_set_text(s_titleLbl, "定阅播放");
}

/* ===== 音量弹层（模态；先 set 后 cmd 防丢步，NetRadioUI voladj 同款顺序） ===== */

static void ui_vol_close()
{
    if (s_volOvl)
    {
        lv_obj_del(s_volOvl);
        s_volOvl = s_volVal = NULL;
    }
    s_volReleaseMs = 0;
}

static void ui_vol_step(int dir)
{
    /* 有符号中间量 + 双向钳位（互审 P1-D1：uint8 下溢 0-1=255→31 爆音）；
     * 订阅播放走网收音频链=网收槽（分源方案 §3.6） */
    int v = (int)volmap_get_net() + dir;
    if (v < 0)
        v = 0;
    if (v > 31)
        v = 31;
    volmap_notify_net((uint8_t)v); /* 同步真源（网收槽）：下一步 ±1 不丢步 */
    netradio_cmd_volume(v);        /* 立即生效（NCMD_VOLUME 内 notify_net 幂等回写） */
    if (!s_volOvl && s_scr)
    {
        s_volOvl = lv_obj_create(s_scr); /* 晚创建=置顶，半透明不盖全屏 */
        lv_obj_remove_style_all(s_volOvl);
        lv_obj_set_size(s_volOvl, 120, 74);
        lv_obj_align(s_volOvl, LV_ALIGN_CENTER, 0, 0);
        lv_obj_set_style_bg_color(s_volOvl, lv_color_hex(0x202830), 0);
        lv_obj_set_style_bg_opa(s_volOvl, LV_OPA_90, 0);
        lv_obj_set_style_radius(s_volOvl, 8, 0);
        lv_obj_set_style_border_width(s_volOvl, 1, 0);
        lv_obj_set_style_border_color(s_volOvl, lv_palette_main(LV_PALETTE_LIGHT_BLUE), 0);
        lv_obj_t *cap = lv_label_create(s_volOvl);
        lv_obj_set_style_text_font(cap, uiFontBody(), 0);
        lv_obj_set_style_text_color(cap, lv_palette_main(LV_PALETTE_GREY), 0);
        lv_label_set_text(cap, "音量");
        lv_obj_align(cap, LV_ALIGN_TOP_MID, 0, 8);
        s_volVal = lv_label_create(s_volOvl);
        lv_obj_set_style_text_font(s_volVal, uiFontBody(), 0);
        lv_obj_set_style_text_color(s_volVal, lv_palette_main(LV_PALETTE_LIME), 0);
        lv_obj_align(s_volVal, LV_ALIGN_BOTTOM_MID, 0, -8);
    }
    if (s_volVal)
        lv_label_set_text_fmt(s_volVal, "%d", v);
    s_volReleaseMs = 0; /* 按住期间不倒计时 */
}

static void ui_rebuild_list()
{
    if (!s_listCont)
        return;
    lv_obj_clean(s_listCont);
    h_spin = NULL; /* clean 后旧转圈句柄失效（§14） */
    if (s_spinTimer)
    {
        lv_timer_delete(s_spinTimer);
        s_spinTimer = NULL;
    }
    for (int i = 0; i < WDAV_MAX_ROWS; ++i)
        s_rowLbls[i] = NULL;

    if (s_state == WD_LIST && !webdavui_cfg_ready())
    {
        lv_obj_t *lbl = lv_label_create(s_listCont);
        lv_label_set_text(lbl, "未配置服务器\n请在配置门户\n「订阅播放」段填写\n长按拨轮返回主页");
        lv_obj_set_style_text_font(lbl, uiFontBody(), 0);
        lv_obj_align(lbl, LV_ALIGN_CENTER, 0, 0);
        return;
    }
    /* §14 空态反馈（用户 B354 报「卡在上面不知道加载成功没」：WD_FILES 加载中/失败
     * 原来完全空白）——WD_LIST/WD_FILES 统一处理：加载中=阶段文本+转圈；失败=原因
     * +短按重试；真空=目录为空 */
    if (s_entryN == 0)
    {
        lv_obj_t *lbl = lv_label_create(s_listCont);
        lv_obj_set_style_text_font(lbl, uiFontBody(), 0);
        lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_width(lbl, 312);
        if (s_busyReq)
        {
            /* 加载中：阶段文本（worker 实时回写：连接WiFi…Ns/连接服务器/加载目录） */
            lv_obj_set_style_text_color(lbl, lv_palette_main(LV_PALETTE_LIGHT_BLUE), 0);
            lv_label_set_text(lbl, (const char *)s_phaseTxt); /* 图标只留上方转圈一个（原文本前重复一颗） */
            if (!h_spin) /* 转圈符号（自转，pivot=中心） */
            {
                h_spin = lv_label_create(s_listCont);
                lv_obj_set_style_text_font(h_spin, &lv_font_montserrat_14, 0);
                lv_obj_set_style_text_color(h_spin, lv_palette_main(LV_PALETTE_LIGHT_BLUE), 0);
                lv_label_set_text(h_spin, LV_SYMBOL_REFRESH);
                lv_obj_align(h_spin, LV_ALIGN_CENTER, 0, -34);
                lv_obj_set_style_transform_pivot_x(h_spin, LV_PCT(50), 0);
                lv_obj_set_style_transform_pivot_y(h_spin, LV_PCT(50), 0);
                s_spinDeg = 0;
                lv_obj_set_style_transform_rotation(h_spin, 0, 0);
                if (!s_spinTimer)
                    s_spinTimer = lv_timer_create(spinTimerCb, 50, NULL);
            }
        }
        else if (s_loadFailRc != 0)
        {
            lv_obj_set_style_text_color(lbl, lv_palette_main(LV_PALETTE_RED), 0);
            lv_label_set_text_fmt(lbl, "加载失败：%s\n\n短按拨轮重试", wdav_rc_txt(s_loadFailRc));
        }
        else
        {
            lv_obj_set_style_text_color(lbl, lv_palette_main(LV_PALETTE_GREY), 0);
            lv_label_set_text(lbl, "目录为空");
        }
        lv_obj_align(lbl, LV_ALIGN_CENTER, 0, s_busyReq ? 10 : 0);
        return;
    }

    /* 行窗口：焦点行居中滚动。几何走 UiFont 统一口径（标准档 24/26、大字档 30/32）：
     * 早前行高写死 20px，大字档 cn_24 行高 26 → 每个字被行盒裁掉上/下沿，看起来
     * 像"残缺方块"（2026-10-30 真机）；行数按可用高度动态算。 */
    const int rowH = uiListRowH();
    const int step = uiListStep();
    const int listTop = 2 + lv_font_get_line_height(uiFontBody()) + 2; /* 标题行盒之后，防大字档压标题 */
    int vis = (170 - listTop) / step;
    if (vis < 1)
        vis = 1;
    if (vis > WDAV_MAX_ROWS)
        vis = WDAV_MAX_ROWS;
    int start = s_focus - vis / 2;
    if (start > s_entryN - vis)
        start = s_entryN - vis;
    if (start < 0)
        start = 0;
    for (int r = 0; r < vis && start + r < s_entryN; ++r)
    {
        int i = start + r;
        lv_obj_t *row = lv_obj_create(s_listCont);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, 320, rowH);
        lv_obj_set_y(row, listTop + r * step);
        /* 图标与名称拆两个 label：cn_14/cn_24 不含 LV_SYMBOL 私有区字形，混排会让
         * 整行退化成 Montserrat 的豆腐块（2026-10-30 真机「目录名方块」根因）。
         * 图标恒 Montserrat_14，名称恒 uiFontBody（标准/大字档互换零缺字）。 */
        lv_obj_t *iconLbl = lv_label_create(row);
        lv_obj_set_style_text_font(iconLbl, &lv_font_montserrat_14, 0);
        lv_obj_align(iconLbl, LV_ALIGN_LEFT_MID, 4, 0);
        lv_label_set_text(iconLbl, s_entries[i].isDir ? LV_SYMBOL_DIRECTORY : LV_SYMBOL_AUDIO);
        lv_obj_t *lbl = lv_label_create(row);
        lv_obj_set_style_text_font(lbl, uiFontBody(), 0);
        lv_label_set_text(lbl, s_entries[i].name);
        uiFontNoteMissing(s_entries[i].name, uiFontBody()); /* 缺字上报（方案 §3.1-x） */
        /* LONG_DOT 必须同时限宽+限高（单行行盒）：只给宽度时 LVGL 按自动高度整段排版，
         * 长文件名会折行压到下一行（大字档真机/模拟器均复现）；限高后按行尾省略号截断 */
        lv_obj_set_size(lbl, 286, lv_font_get_line_height(uiFontBody()));
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 24, 0);
        bool focused = (i == s_focus);
        lv_color_t c = focused ? lv_palette_main(LV_PALETTE_LIGHT_BLUE) : lv_palette_main(LV_PALETTE_GREY);
        lv_obj_set_style_text_color(lbl, c, 0);
        lv_obj_set_style_text_color(iconLbl, c, 0);
        if (i == s_cur)
        {
            lv_label_set_text(iconLbl, LV_SYMBOL_PLAY);
            lv_obj_set_style_text_color(lbl, lv_palette_main(LV_PALETTE_LIME), 0);
            lv_obj_set_style_text_color(iconLbl, lv_palette_main(LV_PALETTE_LIME), 0);
        }
        s_rowLbls[r] = lbl;
    }
}

#ifdef SIM_BUILD
/* sim 场景专用：强制加载中态（转圈动画视觉验收）。真机构建不编译。 */
void webdavui_sim_busy(int on)
{
    s_busyReq = on != 0;
    if (on)
    {
        s_entryN = 0; /* 隐藏既有列表，走「加载中」空态分支 */
        s_focus = 0;
        snprintf((char *)s_phaseTxt, sizeof(s_phaseTxt), "加载目录...");
    }
    ui_rebuild_list();
}
#endif

static void ui_play_overlay(bool show)
{
    if (show && !s_playOvl && s_scr)
    {
        s_playOvl = lv_obj_create(s_scr);
        lv_obj_remove_style_all(s_playOvl);
        lv_obj_set_size(s_playOvl, 320, 170);
        lv_obj_set_style_bg_opa(s_playOvl, LV_OPA_TRANSP, 0); /* 底色由皮肤自绘（全屏不透明，用户拍板） */
        wdps_build(s_playOvl, s_playSkin);                    /* 六皮肤对象树（§13 方案） */
        s_ovlName = NULL; /* 皮肤化后标题槽由 WdPlaySkin 管理；保留旧字段置空防误用 */
        s_ovlInfo = NULL;
        /* 频谱快刷 30ms 独立 timer（互审 A-1：300ms tick 只有 3fps；m3/m5/m6 有柱，
         * 其它皮肤 wdps_refresh_spectrum 内部空转） */
        if (!s_specTimer)
            s_specTimer = lv_timer_create(specTimerCb, 30, NULL);
    }
    else if (!show && s_playOvl)
    {
        if (s_specTimer)
        {
            lv_timer_del(s_specTimer);
            s_specTimer = NULL;
        }
        wdps_destroy(); /* 清皮肤静态句柄（对象随 s_playOvl 删除） */
        lv_obj_del(s_playOvl);
        s_playOvl = s_ovlName = s_ovlInfo = NULL;
    }
}

static void ui_refresh_play()
{
    if (!s_playOvl || s_cur < 0 || s_cur >= s_entryN)
        return;
    NetRadioStatus st;
    netradio_get_status(&st);
    /* 曲名/集数/时码 → 皮肤数据层（互审 B-2：只有真实来源的数据进皮肤） */
    static char s_nameBuf[96];
    snprintf(s_nameBuf, sizeof(s_nameBuf), "%s", s_entries[s_cur].name);
    /* 去扩展名（.wma/.mp3/.flac）供标题槽；副行保留原名信息 */
    char *dot = strrchr(s_nameBuf, '.');
    if (dot && strlen(dot) <= 5)
        *dot = 0;

    static char s_subABuf[96];
    snprintf(s_subABuf, sizeof(s_subABuf), "%s", s_curDir[0] ? s_curDir : "根目录");
    /* 目录末段（去尾斜杠）+ 集数 */
    size_t tl = strlen(s_subABuf);
    while (tl > 0 && s_subABuf[tl - 1] == '/')
        s_subABuf[--tl] = 0;
    char *seg = strrchr(s_subABuf, '/');
    char s_subA2[96];
    snprintf(s_subA2, sizeof(s_subA2), "%s", seg ? seg + 1 : s_subABuf); /* 副行=目录名（m7 书名槽） */

    char s_subB[24];
    snprintf(s_subB, sizeof(s_subB), "VOL %u", (unsigned)volmap_get_net());

    uint8_t pst = WDPST_PLAYING;
    if (s_wws == WWS_PENDING)
        pst = (st.errInfo[0] || s_failStreak > 0) ? WDPST_RECONNECT : WDPST_CONNECTING;
    else if (st.playState == NP_PAUSED)
        pst = WDPST_PAUSED;
    else if (s_wws == WWS_IDLE)
        pst = WDPST_FAILED;

    int total = 0; /* 只数可播项（互审 B-2：目录项不进分母） */
    for (int i = 0; i < s_entryN; i++)
        if (!s_entries[i].isDir)
            total++;
    int curIdx = 0;
    for (int i = 0; i <= s_cur && i < s_entryN; i++)
        if (!s_entries[i].isDir)
            curIdx++;

    WdPlayData d = {};
    d.title = s_nameBuf;
    d.subA = s_subA2;
    d.subB = s_subB;
    d.codec = st.codec;
    d.cur = curIdx - 1;
    d.total = total;
    d.playSec = st.playSeconds;
    d.durSec = st.extDurSec;
    d.bitrateKbps = st.bitrateKbps;
    d.vol = volmap_get_net(); /* 网收槽（分源方案 §3.6：订阅播放走网收音频链） */
    d.state = pst;
    wdps_refresh(s_playSkin, &d);

    uiFontNoteMissing(s_entries[s_cur].name, uiFontBody()); /* 缺字上报 */
}

static void jump_to(int idx); /* 播放队列跳转（定义在动作区） */
static void play_from(int idx); /* RC 待播消费用前置（定义在动作区） */

/* tick（LVGL 上下文）：消费 worker 快照 + 停稳提交 + 弹层自动关 */
static void tickTimerCb(lv_timer_t *t)
{
    (void)t;
    if (s_refreshReq)
    {
        s_refreshReq = false;
        ui_rebuild_list();
        /* RC 待播消费（v1.1 §6.2）：列表就绪且加载成功 → 从待播项起队列连播。
         * 目录快照复核（本次 reload 须就是挂槽目录，防 arm→消费窗口被并发 NAV
         * 改向）；加载失败/越界清槽（页面经 ls fail 自行呈现）。 */
        if (s_rcAutoPlay >= 0)
        {
            int i = s_rcAutoPlay;
            s_rcAutoPlay = -1;
            if (s_loadFailRc == 0 && strcmp(s_curDir, s_rcAutoPlayDir) == 0 &&
                i < s_entryN && !s_entries[i].isDir)
                play_from(i);
        }
    }
    /* 旋转换集停稳提交（§10.3-1：≥600ms 无旋转才提交；复用 300ms tick，实际 600~900ms） */
    if (s_dialOff != 0 && s_state == WD_PLAYING && uiMillis() - s_dialAtMs >= 600)
    {
        int target = s_cur + s_dialOff;
        s_dialOff = 0;
        if (target >= 0 && target < s_entryN && target != s_cur &&
            !s_entries[target].isDir)
            jump_to(target); /* 目标==s_cur（边界钳回）→ 取消不重投，防同曲重启（互审 P1-B1） */
        else if (s_playOvl)
            ui_refresh_play(); /* 未成行：恢复显示当前曲 */
    }
    if (s_volOvl && s_volReleaseMs && uiMillis() - s_volReleaseMs > 1000)
        ui_vol_close(); /* 松开 1s 自动关 */
    if (s_playStateDirty)
    {
        s_playStateDirty = false;
        if (s_state == WD_PLAYING)
        {
            ui_play_overlay(s_cur >= 0);
            ui_refresh_play();
        }
        else
            ui_rebuild_list();
    }
    else if (s_state == WD_PLAYING && s_playOvl && s_wws == WWS_PLAYING && s_dialOff == 0)
    {
        ui_refresh_play(); /* 进度周期刷新（预览期不覆盖候选曲名） */
    }
}

/* ================= 动作 ================= */

/* kick 失败的诚实呈现（真机 2.26.17 实锤：FM 在播+堆碎片 largest=3KB → 12KB
 * 内部栈 malloc 必败 → 旧版静默=页面永卡「加载中」）。无 worker=无条目写者，
 * 此处清 s_entryN 不违反单写者规则（R1 防的是在途写撕裂）。短按拨轮=重试。 */
static void wd_kick_fail_ui(void)
{
    RC_LOCK();
    s_entryN = 0;
    s_busyReq = false;
    s_wcmd = WCMD_NONE;
    s_loadFailRc = -109;
    snprintf((char *)s_phaseTxt, sizeof(s_phaseTxt), "内存不足（稍后重试）");
    RC_UNLOCK();
    s_refreshReq = true;
    ui_rebuild_list();
}

/* 浏览加载签发（v1.1 §8 R1/R3 共用收口）：持锁写路径/状态/命令并预置 busy。
 * **不清 s_entryN**（单写者规则——旧列表保留到新目录完成，视觉由 refreshReq
 * 重建+busy 分支呈现）；调用方先 worker_kick 成功才可调本函数。 */
static void load_issue_locked(const char *path, WdUiState st)
{
    RC_LOCK();
    snprintf(s_pendingPath, sizeof(s_pendingPath), "%s", path);
    snprintf(s_curDir, sizeof(s_curDir), "%s", path);
    s_state = st;
    s_focus = 0;
    s_wcmd = WCMD_LOAD_DIR; /* 先置命令再 kick（worker 可能在 kick 内同步取走） */
    s_busyReq = true;       /* R3：签发方预置，封「签发→worker 取令牌」100ms busy 空窗 */
    s_loadFailRc = 0;
    snprintf((char *)s_phaseTxt, sizeof(s_phaseTxt), "加载目录...");
    RC_UNLOCK();
}

static void enter_dir(int idx)
{
    if (idx < 0 || idx >= s_entryN)
        return;
    /* 先建工人（建不出来=零状态污染+失败态呈现），再落浏览状态 */
    if (!worker_kick())
    {
        wd_kick_fail_ui();
        return;
    }
    /* v3.1：href=从根起完整路径（含目录尾 '/'），直接作新浏览路径 */
    load_issue_locked(s_entries[idx].href, WD_FILES);
    worker_kick(); /* sim：命令已落槽后同步执行假体（真机=幂等 no-op） */
    s_refreshReq = true;
    ui_update_title();
    ui_rebuild_list();
}

/* 父目录计算（go_parent_dir / RC up 共用，2026-11-19 收口）：
 * 截末段 → 下界钳位到 s_rootDir（初始目录，挂载点相对；""=挂载根）→ 非空补尾 '/'。
 * 形态 B（根 URL + dir=/dav/）上翻到 /dav/ 即停，防请求服务器根（alist 405）。 */
static void parent_dir_of(const char *cur, char *out, size_t cap)
{
    char tmp[WDAV_HREF_CAP + 128]; /* 目录路径实际 ≤ href 上限 + basePath */
    snprintf(tmp, sizeof(tmp), "%s", (cur && cur[0]) ? cur : "/");
    size_t tl = strlen(tmp);
    while (tl > 1 && tmp[tl - 1] == '/')
        tmp[--tl] = 0;
    char *slash = strrchr(tmp, '/');
    if (slash && slash != tmp)
        *slash = 0;
    else
        tmp[0] = 0; /* 到根 */
    if (s_rootDir[0])
    {
        size_t rl = strlen(s_rootDir);
        /* tmp 为空或其段级前缀与 rootDir 不符 = 越过初始目录 → 钳位 */
        if (tmp[0] == 0 || strncmp(tmp, s_rootDir, rl) != 0)
            snprintf(tmp, sizeof(tmp), "%s", s_rootDir);
    }
    size_t ol = strlen(tmp);
    if (ol > 1 && tmp[ol - 1] != '/' && ol + 1 < sizeof(tmp))
    {
        tmp[ol++] = '/';
        tmp[ol] = 0;
    }
    snprintf(out, cap, "%s", tmp);
}

static void go_parent_dir()
{
    char tmp[WDAV_PATH_CAP];
    parent_dir_of(s_curDir, tmp, sizeof(tmp));
    if (!worker_kick())
    {
        wd_kick_fail_ui();
        return;
    }
    load_issue_locked(tmp, (tmp[0] == 0) ? WD_LIST : WD_FILES);
    worker_kick(); /* sim 同步假体（真机幂等） */
    s_refreshReq = true;
    ui_update_title();
    ui_rebuild_list();
}

/* 用户点文件（LVGL 上下文）：仲裁显式接管（§3.1-ii）→ 投 worker 连播 */
static void play_from(int idx)
{
    if (idx < 0 || idx >= s_entryN || s_entries[idx].isDir)
        return;
    /* 连播引擎必须在投递前活着（终态消费/自动续播全在 worker；真机 2.26.17：
     * FM 碎片下 12KB 栈 malloc 必败——先 kick 失败即拒，不残害仲裁/音频链）。
     * 放在 arb_take 之前：失败时 FM 免被踢。 */
    if (!worker_kick())
    {
        app_ui_toast("内存不足，稍后重试");
        return;
    }
    cast_arb_take(CAST_OWNER_NET);  /* 抢播三连之一：踢推送（对齐 netradio_cmd_play 先例） */
    radio_cmd_power(false);         /* 其二：关 SI4732 */
    char url[WDAV_PATH_CAP];
    build_full_url(s_curDir, &s_entries[idx], url, sizeof(url));
    if (!url[0])
        return; /* 编码超限拒发（复审⚠-b：原空 URL 无声失败无提示） */
    netradio_ext_set_auth(s_cfgUser, s_cfgPwd); /* P0-1：Basic 凭据接线（空也调=复位残留） */
    netradio_cmd_play_ext_ex(url, s_entries[idx].name, NET_EXT_TAG_WEBDAV); /* 其三：IO3 静音窗/DAC/功放闸在 doPlay 链 */
    s_cur = idx;
    s_stopByUser = false;
    s_failStreak = 0;
    s_stallRetried = 0;
    s_pendRetry = 0; /* 新意图重置重投计数（§12） */
    s_lastPlaySec = -1;
    s_playSecStallMs = uiMillis();
    s_selfCheckMs = uiMillis();
    s_wws = WWS_PENDING;
#ifdef SIM_BUILD
    s_wws = WWS_PLAYING; /* sim 无 worker 四态机：直接视作起播成功（覆盖层状态字可验） */
#endif
    s_state = WD_PLAYING;
    s_playStateDirty = true;
    wdav_heap_probe("play-pre"); /* 诊断：投 play_ext 前 */
}

static void stop_playback()
{
    s_stopByUser = true;
    netradio_cmd_stop(); /* SUPERSEDED→TAG_WEBDAV 槽；worker 消费后停队 */
    s_dialOff = 0; /* 停播取消在途旋转预览 */
    s_state = WD_FILES;
    ui_vol_close(); /* 互审 B-6：停播顺手关音量弹层（防残留到松开 1s 后） */
    ui_play_overlay(false);
    s_playStateDirty = true;
}

/* 播放队列跳转（播放态旋转停稳提交 / 键2键3 共用；idx 合法性由调用方保证） */
static void jump_to(int idx)
{
    if (idx < 0 || idx >= s_entryN || s_entries[idx].isDir)
        return;
    s_cur = idx;
    s_failStreak = 0;
    s_stallRetried = 0;
    s_pendRetry = 0; /* 新意图重置重投计数（§12） */
    s_lastPlaySec = -1;
    s_playSecStallMs = uiMillis();
    s_wws = WWS_PENDING;
#ifdef SIM_BUILD
    s_wws = WWS_PLAYING; /* sim 无 worker 四态机：直升播放态（同 play_from，覆盖层状态字可验） */
#endif
    start_next();
    s_playStateDirty = true;
}

/* ================= 物理键（网收键位语义：键2=上一首 键3=下一首；审查⚠11） ================= */
static void start_next(void); /* 定义在 worker 区（SIM_BUILD 下为空桩：sim 不真播） */

static bool davKeyRaw(uint8_t key, uint8_t gesture)
{
    /* 互审 F：仅单击消费；长按/双击落回绑定矩阵（CTX_GLOBAL 键2/3 长按/双击=KA_NONE 静默） */
    if (gesture != KG_CLICK)
        return false;
    if (s_state != WD_PLAYING || s_cur < 0)
        return false; /* 非播放态不消费（落回绑定矩阵） */
    if (key == 2 && s_cur > 0 && !s_entries[s_cur - 1].isDir)
    { /* 上一首 */
        jump_to(s_cur - 1);
        return true;
    }
    if (key == 3 && s_cur + 1 < s_entryN && !s_entries[s_cur + 1].isDir)
    { /* 下一首 */
        jump_to(s_cur + 1);
        return true;
    }
    /* 互审 P1-B1：边界曲（首曲键2/末曲键3）也吞掉——防落矩阵 KA_ROT 透传成
     * DIAL_UP/DOWN 走旋转通道后同曲重启 */
    if (key == 2 || key == 3)
        return true;
    return false;
}

/* ================= 页面事件 ================= */

/* 沿方向找下一个可播（非目录）条目；越界返回 -1（该方向无可播项） */
static int dial_next_playable(int from, int dir)
{
    int n = from + dir;
    while (n >= 0 && n < s_entryN && s_entries[n].isDir)
        n += dir;
    return (n >= 0 && n < s_entryN) ? n : -1;
}

static void davOnEvent(DialEvent ev, int8_t steps)
{
    switch (ev)
    {
    case DIAL_UP:
    case DIAL_DOWN:
        if (s_volOvl)
        {
            ui_vol_step(ev == DIAL_UP ? 1 : -1); /* 音量弹层期模态（互审 P2-D2，对齐 NU_ADJ） */
            break;
        }
        if (s_state == WD_PLAYING)
        {
            /* 旋转换集停稳锚（§10.3-1）：只记相对偏移+即时预览，停稳 600ms 由 tick 提交 */
            if (s_cur < 0 || s_entryN <= 0)
                break;
            int dir = (ev == DIAL_UP) ? 1 : -1;
            int target = s_cur + s_dialOff;
            for (int8_t i = 0; i < steps; ++i)
            {
                int n = dial_next_playable(target, dir);
                if (n < 0)
                    break; /* 该方向到头：钳住 */
                target = n;
            }
            if (target == s_cur + s_dialOff)
                break; /* 无变化不重盖时间戳（防长停误提交） */
            s_dialOff = target - s_cur;
            s_dialAtMs = uiMillis();
            if (s_playOvl)
            {
                /* 皮肤无关预览接口（互审 B-4/E-3：每皮肤标题槽不同） */
                wdps_preview_name(s_playSkin, s_entries[target].name);
                uiFontNoteMissing(s_entries[target].name, uiFontBody());
            }
        }
        else
        {
            int max = s_entryN - 1;
            for (int8_t i = 0; i < steps; ++i)
                s_focus = (s_focus < max) ? s_focus + 1 : 0; /* 回绕式（串口导航成规） */
            for (int8_t i = 0; i < -steps; ++i)
                s_focus = (s_focus > 0) ? s_focus - 1 : max;
            ui_rebuild_list();
        }
        break;
    case DIAL_CLICK:
        if (s_volOvl)
        {
            ui_vol_close(); /* 弹层期短按=关闭（NU_ADJ 同款） */
            break;
        }
        if (s_state == WD_PLAYING)
        {
            if (s_cur >= 0)
                netradio_cmd_playpause(); /* 暂停/继续（doPauseToggle 对 ext 生效，用户拍板） */
        }
        else if (s_state == WD_LIST)
        {
            /* §14 加载失败态短按=重试当前目录（原 enter_dir 会越界） */
            if (s_entryN == 0 && !s_busyReq && s_loadFailRc != 0)
            {
                if (!worker_kick())
                    wd_kick_fail_ui(); /* 建工人失败：诚实失败态（重试再试 kick） */
                else
                {
                    load_issue_locked(s_curDir, s_state); /* v1.1 §8 R3：签发收口 */
                    worker_kick(); /* sim 同步假体（真机幂等） */
                    s_refreshReq = true;
                    ui_rebuild_list();
                }
            }
            else
                enter_dir(s_focus);
        }
        else
        {
            /* §14 文件态空列表（加载失败）短按=重试 */
            if (s_entryN == 0 && !s_busyReq && s_loadFailRc != 0)
            {
                if (!worker_kick())
                    wd_kick_fail_ui();
                else
                {
                    load_issue_locked(s_curDir, s_state);
                    worker_kick(); /* sim 同步假体（真机幂等） */
                    s_refreshReq = true;
                    ui_rebuild_list();
                }
            }
            else if (s_focus < s_entryN && s_entries[s_focus].isDir)
                enter_dir(s_focus); /* 深层目录继续下钻 */
            else
                play_from(s_focus);
        }
        break;
    case DIAL_DOUBLE_CLICK:
        /* 拨轮手势层真双击不发第一击 CLICK（DialEncoder.h:36），无「先暂停再停止」时序 */
        if (s_state == WD_PLAYING)
            stop_playback(); /* 停播回列表（原短按职责移交，用户拍板） */
        else if (s_state == WD_FILES)
            go_parent_dir(); /* 回上级（原长按职责移交） */
        break;
    case DIAL_LONG_PRESS:
        ui_vol_close(); /* 防御：弹层未关时长按沿 */
        app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250); /* 简单页退出惯例（离页即停=davDeleteCb 契约） */
        break;
    case DIAL_HOLD_UP:
    case DIAL_HOLD_DOWN:
        ui_vol_step(ev == DIAL_HOLD_UP ? 1 : -1); /* 按住旋转=音量步进（每格一发） */
        break;
    case DIAL_PRESS_UP:
        if (s_volOvl)
            s_volReleaseMs = uiMillis(); /* 松开 → tick 1s 自动关 */
        break;
    default:
        break;
    }
}

static void davDeleteCb(lv_event_t *e)
{
    (void)e;
    /* 离页即停播+持网释放（§3.2-4/§3.1-vii 同一钩子；幂等） */
    RC_LOCK();
    s_stopByUser = true;
    s_rcAutoPlay = -1; /* v1.1 §6.2（互审 P1-1）：离页=RC 播放意图作废（防幽灵自动起播） */
    s_wws = WWS_IDLE;
    s_cur = -1;
    s_dialOff = 0;
    s_wcmd = WCMD_QUIT; /* worker 离页自灭（§10.3-4：QUIT 分支内补幂等 stop 收口在途投递） */
    RC_UNLOCK();
    netradio_cmd_ext_leave(); /* §10 真机根修：先解除持有位（stop 全终结链照常走） */
    netradio_cmd_stop();
    if (s_tickTimer)
    {
        lv_timer_del(s_tickTimer);
        s_tickTimer = NULL;
    }
    if (s_specTimer)
    {
        lv_timer_del(s_specTimer); /* 频谱快刷随页删除（overlay 对象已随屏销毁） */
        s_specTimer = NULL;
    }
    if (s_spinTimer)
    {
        lv_timer_del(s_spinTimer); /* 转圈定时器随页删除（h_spin 随屏销毁） */
        s_spinTimer = NULL;
    }
    h_spin = NULL;
    wdps_destroy();
    s_scr = NULL;
    s_listCont = NULL;
    s_playOvl = NULL;
    /* 音量弹层随屏删除（子对象），只清引用防悬垂 */
    s_volOvl = s_volVal = NULL;
    s_volReleaseMs = 0;
    volmap_flush(); /* 音量真源落盘（对齐 netDeleteCb:1566） */
    wdav_heap_probe("page-leave"); /* 诊断：离页（停播+持网释放）后 */
}

static void davCreate(lv_obj_t *scr)
{
    wdav_heap_probe("page-pre"); /* 诊断：进页前（判定坏块是否早于本页） */
    s_scr = scr;
    s_focus = 0;
    /* v1.1 §6.2（互审 P0-2 R1）：不再清 s_entryN——旧列表保留到新目录加载完成，
     * s_entryN 写者唯一=worker；s_dialOff=0 保留（旋转预览残留与列表无关） */
    s_dialOff = 0;
    s_stopByUser = false; /* 快速退/进残留清理（互审 P2-E3：防 EOF 被当用户停） */
    cfgLoad();
    cfgDerive(); /* 2026-11-19：origin/basePath/rootDir 派生（幂等；cfg 变更后重算） */
#ifndef SIM_BUILD
    { /* 播放皮肤记忆（NVS webdav/pskin；默认 m3 定稿） */
        Preferences p;
        if (p.begin("webdav", true))
        {
            uint8_t sk = p.getUChar("pskin", WDPS_IPOD);
            if (sk < WDPS_COUNT)
                s_playSkin = sk;
            p.end();
        }
    }
#endif
    /* 状态门（v1.1 §6.2）：RC 待播 → 初始目录取挂槽时的目录快照（s_rcAutoPlayDir，
     * 消费在 tick refreshReq 处）；否则既有 P0-2 语义零变化（cfgDir/根） */
    RC_LOCK();
    if (s_rcAutoPlay >= 0)
    {
        s_state = (s_rcAutoPlayDir[0] == 0) ? WD_LIST : WD_FILES;
        snprintf(s_curDir, sizeof(s_curDir), "%s", s_rcAutoPlayDir);
        snprintf(s_pendingPath, sizeof(s_pendingPath), "%s", s_rcAutoPlayDir);
    }
    else if (s_rootDir[0])
    {
        s_state = WD_FILES;
        snprintf(s_curDir, sizeof(s_curDir), "%s", s_rootDir);
        snprintf(s_pendingPath, sizeof(s_pendingPath), "%s", s_rootDir);
    }
    else
    {
        s_state = WD_LIST;
        s_curDir[0] = 0;
        s_pendingPath[0] = 0;
    }
    RC_UNLOCK();

    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    s_titleLbl = lv_label_create(scr);
    lv_label_set_text(s_titleLbl, "定阅播放");
    lv_obj_set_style_text_font(s_titleLbl, uiFontBody(), 0);
    lv_obj_set_style_text_color(s_titleLbl, lv_palette_main(LV_PALETTE_LIGHT_BLUE), 0);
    /* 目录名可能长：限宽+限高单行行盒截断（同款行盒教训见 ui_rebuild_list LONG_DOT 注） */
    lv_obj_set_size(s_titleLbl, 312, lv_font_get_line_height(uiFontBody()));
    lv_label_set_long_mode(s_titleLbl, LV_LABEL_LONG_DOT);
    lv_obj_align(s_titleLbl, LV_ALIGN_TOP_MID, 0, 2);
    ui_update_title(); /* 文件态显示当前目录名（s_curDir 已由状态门设好） */

    s_listCont = lv_obj_create(scr);
    lv_obj_remove_style_all(s_listCont);
    lv_obj_set_size(s_listCont, 320, 170);
    lv_obj_set_y(s_listCont, 0);

    /* 进页即持网+加载目录（先置命令再 kick：worker 可能在 kick 返回前就取走命令，
     * 早期顺序在 sim 同步假体下会丢首载；pendingPath 已在状态门处设置）。
     * v3.6：worker 收到 LOAD_DIR 时先等 WiFi 就绪再 PROPFIND（修冷启动
     * wifi=0 → EHOSTUNREACH → rc=-106 的竞态——ext_enter 发起 WiFi 连接但
     * worker 不等它就绪就 connect）。 */
    RC_LOCK();
    s_wcmd = WCMD_LOAD_DIR;
    s_busyReq = true;
    s_loadFailRc = 0; /* 进页=新一轮加载（§14 残留失败态清理） */
    snprintf((char *)s_phaseTxt, sizeof(s_phaseTxt), "加载目录...");
    RC_UNLOCK();
    netradio_cmd_ext_enter();
    if (!worker_kick())
    {
        /* 建工人失败（碎片/FM 在播）：待播作废+诚实失败态（防幽灵自动起播+永卡加载中） */
        RC_LOCK();
        s_rcAutoPlay = -1;
        s_busyReq = false;
        s_wcmd = WCMD_NONE;
        s_loadFailRc = -109;
        snprintf((char *)s_phaseTxt, sizeof(s_phaseTxt), "内存不足（稍后重试）");
        RC_UNLOCK();
    }

    ui_rebuild_list();

    s_tickTimer = lv_timer_create(tickTimerCb, 300, NULL);
    lv_obj_add_event_cb(scr, davDeleteCb, LV_EVENT_DELETE, NULL);
    wdav_heap_probe("page-created"); /* 诊断：页面对象树建完 */
}

const AppPage webdavPage = {davCreate, davOnEvent, NULL, CTX_GLOBAL, NULL, 0, davKeyRaw};

/* ================= RC 远控桥（docs/远程控制WebDAV页签方案.md §6.1/§8）================= */

void webdavui_rc_init(void)
{
    RC_LOCK(); /* 静态互斥懒创建预热（临界区内创建零堆，互审 P2-7） */
    RC_UNLOCK();
}

/* 目录末段显示名：s_curDir 存储态已是 percent-decoded 裸 UTF-8（enter_dir 存 href
 * 解码体、cfgDir 存用户原文，worker 请求时才重编码——build_full_url 注释同账），
 * 直接取末段免 decode（互审 P2-11）。恒 NUL 收尾；根=空串。 */
static void rc_dir_name(const char *dir, char *out, size_t cap)
{
    out[0] = 0;
    if (!dir || !dir[0])
        return;
    size_t l = strlen(dir);
    while (l > 0 && dir[l - 1] == '/')
        l--;
    if (l == 0)
        return;
    const char *end = dir + l;
    const char *seg = end;
    while (seg > dir && seg[-1] != '/')
        seg--;
    size_t n = (size_t)(end - seg);
    if (n >= cap)
    {
        seg += n - (cap - 1);
        n = cap - 1;
    }
    memcpy(out, seg, n);
    out[n] = 0;
}

void webdavui_rc_snapshot(WdRcSnap *out)
{
    if (!out)
        return;
    RC_LOCK();
    out->gen = s_gen;
    /* busy 含「签发→worker 取令牌」间隙（§8 R3）：wcmd 在槽=加载已排队 */
    out->busy = (s_busyReq || s_wcmd == WCMD_LOAD_DIR) ? 1 : 0;
    out->failRc = s_loadFailRc;
    out->total = s_entryN;
    out->cur = s_cur; /* 放松原子（显示性） */
    out->st = s_wws;
    rc_dir_name(s_curDir, out->dirName, sizeof(out->dirName));
    RC_UNLOCK();
}

int webdavui_rc_entries_copy(int off, int max, WdRcEntry *out)
{
    if (!out || max <= 0 || off < 0)
        return 0;
    RC_LOCK();
    if (s_busyReq || s_wcmd == WCMD_LOAD_DIR)
    {
        RC_UNLOCK();
        return 0; /* busy 期条目正被 worker 重建（调用方先 snapshot 让路；双保险） */
    }
    int n = 0;
    for (int i = off; i < s_entryN && n < max; i++, n++)
    {
        snprintf(out[n].name, sizeof(out[n].name), "%s", s_entries[i].name);
        out[n].size = s_entries[i].size;
        out[n].isDir = s_entries[i].isDir ? 1 : 0;
    }
    RC_UNLOCK();
    return n;
}

bool webdavui_rc_nav_apply(int a)
{
    char path[WDAV_PATH_CAP]; /* 2KB 栈缓冲：LVGL 任务上下文（go_parent_dir tmp 同先例） */
    WdUiState st = WD_LIST;
    if (!s_cfgDerived)
    {
        cfgLoad();
        cfgDerive(); /* RC 首拍可能早于进页：先算 origin/basePath/rootDir */
    }
    RC_LOCK();
    if (!s_cfgUrl[0])
    {
        RC_UNLOCK();
        return false; /* 未配置（HTTP 层已预检，双保险） */
    }
    bool ok = true;
    if (a >= 0)
    {
        /* idx 形态读条目：busy 期条目正被重建=读数不可信 → 按 stale 拒；
         * 目标必须是**目录**（真机 2.26.17 首烧实锤：误用 play 的 !isDir 判据
         * 会把进目录导航全数静默拒——nav 与 play 语义在此互补，勿再混）。
         * up/root/reload 不读条目，busy 期照常排队=覆盖式导航语义保留。 */
        if (s_busyReq || s_wcmd == WCMD_LOAD_DIR || a >= s_entryN || !s_entries[a].isDir)
            ok = false;
        else
        {
            snprintf(path, sizeof(path), "%s", s_entries[a].href);
            st = WD_FILES;
        }
    }
    else if (a == -1) /* up：父目录（与 go_parent_dir 共用 parent_dir_of，含下界钳位） */
    {
        parent_dir_of(s_curDir, path, sizeof(path));
        st = (path[0] == 0) ? WD_LIST : WD_FILES;
    }
    else if (a == -2) /* root：浏览根（初始目录，非服务器根；2026-11-19 兼容批） */
    {
        snprintf(path, sizeof(path), "%s", s_rootDir);
        st = (path[0] == 0) ? WD_LIST : WD_FILES;
    }
    else /* reload（-3）：首载对齐 davCreate 状态门（§4 D3）——curDir 空→rootDir */
    {
        if (s_curDir[0])
            snprintf(path, sizeof(path), "%s", s_curDir);
        else if (s_rootDir[0])
            snprintf(path, sizeof(path), "%s", s_rootDir);
        else
            ok = false; /* 无浏览态且无初始目录=无从重载 */
        st = (path[0] == 0) ? WD_LIST : WD_FILES;
    }
    if (!ok)
    {
        RC_UNLOCK();
        return false; /* stale/越界：静默拒（页面 gen 轮询自愈） */
    }
    RC_UNLOCK();
    /* 先建工人再落状态（真机实锤：FM 碎片下 12KB 栈 malloc 必败——kick 失败
     * 即刻返回，命令/目录/代数零污染。失败同时置 ls.fail=-109 反馈页面：
     * 否则页面 gen=0 空态无限自愈循环、用户只见「加载不出来」无原因
     * （2026-11-15 真机实锤：FM 在播 int=10K 时浏览必踢且无提示）） */
    if (!worker_kick())
    {
        RC_LOCK();
        s_loadFailRc = -109; /* ls.fail 反馈：内存不足（页面停自愈、显原因） */
        s_gen++;             /* gen 推进：页面拉到 fail 态而非空态 */
        RC_UNLOCK();
        return false;
    }
    RC_LOCK();
    snprintf(s_pendingPath, sizeof(s_pendingPath), "%s", path);
    snprintf(s_curDir, sizeof(s_curDir), "%s", path);
    s_state = st;
    s_focus = 0;
    s_wcmd = WCMD_LOAD_DIR;
    s_busyReq = true; /* §8 R3：签发方预置 busy */
    s_loadFailRc = 0;
    snprintf((char *)s_phaseTxt, sizeof(s_phaseTxt), "加载目录...");
    RC_UNLOCK();
    worker_kick(); /* sim：命令已落槽后同步执行假体（真机=幂等 no-op） */
    s_refreshReq = true;
    ui_update_title();
    ui_rebuild_list();
    return true;
}

bool webdavui_rc_dispatch_play(int idx, uint32_t gen)
{
    bool pageOpen = (s_scr != NULL); /* 执行器=LVGL 上下文，s_scr 稳定 */
    RC_LOCK();
    /* stale 四联判：未配置 / 代数不匹配 / busy 期条目重建中 / 越界或目录 */
    if (!s_cfgUrl[0] || gen != s_gen || s_busyReq || s_wcmd == WCMD_LOAD_DIR ||
        idx < 0 || idx >= s_entryN || s_entries[idx].isDir)
    {
        RC_UNLOCK();
        return false;
    }
    if (pageOpen)
    {
        RC_UNLOCK();
        play_from(idx); /* 页已开：设备同款播放入口（锁外——arb/音频链禁嵌套锁） */
        return true;
    }
    s_rcAutoPlay = idx; /* 页未开：挂待播槽（davCreate 门→tick refreshReq 消费） */
    snprintf(s_rcAutoPlayDir, sizeof(s_rcAutoPlayDir), "%s", s_curDir); /* 目录快照（消费判据） */
    RC_UNLOCK();
    return true;
}

void webdavui_rc_clear_autoplay(void)
{
    RC_LOCK();
    s_rcAutoPlay = -1;
    RC_UNLOCK();
}
