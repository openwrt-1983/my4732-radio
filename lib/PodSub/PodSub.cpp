/**
 * @file PodSub.cpp
 * @brief 播客订阅实现（docs/三源订阅化方案.md §5）
 *
 * 存储：/pod/f0..f3.bin（slot=清单顺序）。无 meta 文件：槽头自带
 * title/url/count/savedAt，掉电按文件自校验重建（互审 P2-9）。
 * 刷新：sub.txt URL（或门户本地文本）→ 每行 feed URL → RSS → 固定记录数组 → 原子写。
 */
#if defined(ARDUINO)
#include "LogGate.h" /* 2.26.13 global log gate */

#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <HTTPClient.h>
#include <WiFiClient.h>
#include <LittleFS.h>
#include <esp_heap_caps.h>
#include <time.h>
#include "PodSub.h"
#include "PodSubUrlLogic.h" /* 2.25.3：喜马专辑页链接识别纯函数（native 可测；2.26.49 仅存 mode 0/1 指引用途） */
#include "PodSubPreLogic.h" /* 2.26.49：预解析清单文本行解析纯函数（native 可测） */
#include "OtaAgent.h"

extern "C" void netSvcWake(void); /* main.cpp 公共唤醒 */

#define POD_HDR_SIZE 340
#define POD_REC_SIZE 624
#define POD_MAGIC "PODF"
#define POD_VER 1
#define POD_RSS_MAX (2 * 1024 * 1024)
#define POD_LIST_MAX (32 * 1024)
#define POD_DIR "/pod"

#define POD_BUDGET_MS 540000u    /* podsub 自身全程预算（mode 0/1 RSS 路径） */

struct __attribute__((packed)) PodEpRec
{
    char title[PODSUB_TITLE_MAX];
    char url[PODSUB_EP_URL_MAX];
    uint32_t duration;
    uint32_t published;
    uint8_t rsv[8];
};
static_assert(sizeof(PodEpRec) == POD_REC_SIZE, "PodEpRec 须 624B");

static bool writeSlot(int slot, const char *title, const char *url, const PodEpRec *eps, int n); /* 前置：专辑路径先于存储段 */

static char s_url[PODSUB_URL_MAX + 1];
static char s_msg[64];
static uint32_t s_lastAt = 0;
static int s_feeds = 0, s_eps = 0;
static bool s_lastOk = false;
/* 2.26.49 代际计数（订阅网站解析下发方案 §4.3，替换 bool s_pending）：
 * request→s_reqGen++；sync_once 入口快照 gen0、终态 s_consGen=gen0；
 * 运行中新增请求 gen0 之后继续累计=不被本次消费吞掉；pending = 两值不等 */
static volatile uint32_t s_reqGen = 0;
static volatile uint32_t s_consGen = 0;
static volatile bool s_refreshing = false;
static volatile uint32_t s_gen = 1;
/* 2.26.15 名称缓存失配自愈请求旗（弹层有集数但列表空案）：preload（LVGL 上下文）
 * 只查不载——发现「feedCount 有账而 nameCache 缺失」置旗即返回，loadAllNames
 * 由任务侧 podsub_tick() 消费（UI 线程零 LittleFS 铁律不破，2.25.0 abort 先例） */
static volatile bool s_nameReloadReq = false;
static uint8_t s_srcMode = 0; /* 数据源模式（IA 重排 2026-11-15）：0=URL 1=本地副本 /pod/subs.txt */
static volatile bool s_saveLocalReq = false; /* 存为本地副本请求（sync_once 消费：URL 拉取→写 subs.txt） */

/* 2.26.2 强制刷新：运行期预算（默认=既有常量；强制模式收紧，结束恢复）。
 * 2.26.49：feedBudget 随喜马专辑详情路径退役（唯一消费者已删） */
static uint32_t s_budgetMs = POD_BUDGET_MS;
static uint32_t s_httpToMs = 25000;
static PodSubProgress s_prog = {SUB_STAGE_CONNECT, 0, 0, SUB_OK};

void podsub_progress_get(PodSubProgress *out)
{
    if (out) *out = s_prog;
}

void podsub_set_forced_budget(uint32_t totalMs)
{
    if (totalMs == 0)
    {
        s_budgetMs = POD_BUDGET_MS;
        s_httpToMs = 25000;
        return;
    }
    s_budgetMs = totalMs;
    s_httpToMs = 10000; /* 清单/单条 GET 收紧（原 25s 会单吃整个预算，互审 P2-c） */
}

/* 强制刷新结算（互审 P0：运行中新请求不被吞）。gen=发起强制刷新时的请求代际
 * 快照（podsub_req_gen()）；只消费 ≤gen 的请求（s_consGen 只前进不回退，防
 * detach 后台任务收尾把 consGen 拉回去复活幽灵 pending）；gen=0 消费全部。 */
void podsub_force_settle(bool ok, const char *msg, uint32_t gen)
{
    s_refreshing = false;
    s_lastOk = ok;
    if (msg && msg[0])
        snprintf(s_msg, sizeof(s_msg), "%s", msg);
    if (gen == 0)
    {
        s_consGen = s_reqGen;
    }
    else
    {
        uint32_t cons = s_consGen;
        if ((int32_t)(gen - cons) > 0)
            s_consGen = gen;
    }
    Preferences p;
    if (p.begin("podsub", false))
    {
        p.putUChar("ok", s_lastOk ? 1 : 0);
        p.putString("msg", s_msg);
        p.end();
    }
}

static bool s_used[PODSUB_FEED_MAX];
/* 2.25.3：feed 序 → 物理槽位映射（loadView 扫描全部槽跳空洞）。
 * 中间槽刷新失败时后续槽不再被遮蔽；访问器一律经本表取文件。 */
static uint8_t s_slotOf[PODSUB_FEED_MAX] = {0, 1, 2, 3};
static char s_feedTitle[PODSUB_FEED_MAX][PODSUB_FEED_TITLE_MAX];
static char s_feedUrl[PODSUB_FEED_MAX][PODSUB_URL_MAX + 1];
static uint16_t s_feedCount[PODSUB_FEED_MAX];
static uint32_t s_feedSaved[PODSUB_FEED_MAX];

static char *s_nameCache[PODSUB_FEED_MAX]; /* count × TITLE，PSRAM；init/刷新后一次性装载 */
static uint16_t s_nameCacheN[PODSUB_FEED_MAX];
static void loadAllNames(void); /* 前置：podsub_init 在定义前调用 */

/* ---------- 工具 ---------- */
static void utf8Clip(char *s, size_t capBytes)
{
    size_t n = strlen(s);
    if (n < capBytes) return;
    n = capBytes - 1;
    while (n && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    s[n] = 0;
}

static void entityDecode(const char *src, size_t n, char *dst, size_t cap)
{
    size_t o = 0;
    for (size_t i = 0; i < n && o + 1 < cap; i++)
    {
        if (src[i] == '&')
        {
            if (i + 4 < n && !strncmp(src + i, "&amp;", 5)) { dst[o++] = '&'; i += 4; continue; }
            if (i + 3 < n && !strncmp(src + i, "&lt;", 4)) { dst[o++] = '<'; i += 3; continue; }
            if (i + 3 < n && !strncmp(src + i, "&gt;", 4)) { dst[o++] = '>'; i += 3; continue; }
            if (i + 5 < n && !strncmp(src + i, "&quot;", 6)) { dst[o++] = '"'; i += 5; continue; }
            if (i + 5 < n && !strncmp(src + i, "&apos;", 6)) { dst[o++] = '\''; i += 5; continue; }
            if (i + 2 < n && src[i + 1] == '#')
            {
                unsigned v = 0;
                size_t j = i + 2;
                int base = 10;
                if (j < n && (src[j] == 'x' || src[j] == 'X')) { base = 16; j++; }
                size_t k = j;
                while (k < n)
                {
                    char c = src[k];
                    int d = (c >= '0' && c <= '9') ? c - '0' : (base == 16 && c >= 'a' && c <= 'f') ? c - 'a' + 10 : (base == 16 && c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
                    if (d < 0) break;
                    v = v * base + d;
                    k++;
                }
                if (k > j && k < n && src[k] == ';' && v && v < 0x80)
                {
                    dst[o++] = (char)v;
                    i = k;
                    continue;
                }
            }
        }
        dst[o++] = src[i];
    }
    dst[o] = 0;
}

static const char *memFind(const char *buf, size_t len, const char *needle)
{
    if (!buf || !needle) return NULL;
    size_t nl = strlen(needle);
    if (nl == 0 || nl > len) return NULL;
    for (size_t i = 0; i + nl <= len; i++)
        if (!memcmp(buf + i, needle, nl)) return buf + i;
    return NULL;
}

/* 从 <tag 后取 > 之前的内容；支持 CDATA；返回结束位置（</tag> 之后） */
static const char *tagText(const char *p, const char *end, const char *tag, char *out, size_t cap)
{
    const char *close = memFind(p, (size_t)(end - p), "</");
    (void)close;
    /* 找 <tag ...> */
    char open[24];
    snprintf(open, sizeof(open), "<%s", tag);
    const char *o = memFind(p, (size_t)(end - p), open);
    if (!o) return NULL;
    const char *gt = (const char *)memchr(o, '>', (size_t)(end - o));
    if (!gt) return NULL;
    const char *c = gt + 1;
    const char *cdata = memFind(c, (size_t)(end - c), "<![CDATA[");
    const char *closeTag = NULL;
    char ct[24];
    snprintf(ct, sizeof(ct), "</%s", tag);
    closeTag = memFind(c, (size_t)(end - c), ct);
    if (!closeTag) return NULL;
    const char *body = c;
    if (cdata && cdata < closeTag)
    {
        body = cdata + 9;
        const char *ce = memFind(body, (size_t)(closeTag - body), "]]>");
        if (ce) { entityDecode(body, (size_t)(ce - body), out, cap); return ce + 3; }
    }
    entityDecode(body, (size_t)(closeTag - body), out, cap);
    return closeTag + 1;
}

static bool attrUrl(const char *p, size_t len, char *out, size_t cap)
{
    const char *u = memFind(p, len, "url=");
    if (!u) return false;
    u += 4;
    if (*u != '"' && *u != '\'') return false;
    char q = *u++;
    const char *e = (const char *)memchr(u, q, (size_t)(p + len - u));
    if (!e) return false;
    if ((size_t)(e - u) >= cap) return false;
    entityDecode(u, (size_t)(e - u), out, cap);
    return out[0] != 0;
}

/* 解析 RSS：feedTitle + episodes（返回条数，-1=不是 RSS） */
static int parseRss(const char *xml, size_t len, PodEpRec *eps, int cap, char *feedTitle, size_t titleCap)
{
    const char *firstItem = memFind(xml, len, "<item");
    if (!firstItem) return -1;
    feedTitle[0] = 0;
    tagText(xml, firstItem, "title", feedTitle, titleCap);
    if (!feedTitle[0]) tagText(xml, firstItem, "itunes:title", feedTitle, titleCap);

    int n = 0;
    const char *p = firstItem;
    while (n < cap)
    {
        const char *item = memFind(p, len - (size_t)(p - xml), "<item");
        if (!item) break;
        const char *ie = memFind(item, len - (size_t)(item - xml), "</item>");
        if (!ie) break;
        PodEpRec rec = {};
        if (!tagText(item, ie, "title", rec.title, sizeof(rec.title)))
            tagText(item, ie, "itunes:title", rec.title, sizeof(rec.title));
        const char *enc = memFind(item, (size_t)(ie - item), "<enclosure");
        bool got = false;
        if (enc)
        {
            const char *egt = (const char *)memchr(enc, '>', (size_t)(ie - enc));
            if (egt) got = attrUrl(enc, (size_t)(egt - enc), rec.url, sizeof(rec.url));
        }
        if (!got)
        {
            const char *mc = memFind(item, (size_t)(ie - item), "<media:content");
            if (mc)
            {
                const char *mgt = (const char *)memchr(mc, '>', (size_t)(ie - mc));
                if (mgt) got = attrUrl(mc, (size_t)(mgt - mc), rec.url, sizeof(rec.url));
            }
        }
        if (got && (strncmp(rec.url, "http://", 7) == 0 || strncmp(rec.url, "https://", 8) == 0) &&
            rec.url[0] && rec.title[0])
        {
            utf8Clip(rec.title, PODSUB_TITLE_MAX);
            utf8Clip(rec.url, PODSUB_EP_URL_MAX);
            eps[n++] = rec;
        }
        p = ie + 7;
    }
    return n;
}

/* ---------- HTTP ---------- */
static bool httpGet(const char *url, size_t cap, String &body, int &code)
{
    body = String();
    code = -1;
    HTTPClient http;
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    http.setTimeout((uint16_t)s_httpToMs); /* 2.26.2：强制刷新模式收紧（默认 25s） */
    http.setUserAgent("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36");
    if (!http.begin(String(url))) return false;
    http.addHeader("Accept-Encoding", "identity");
    code = http.GET();
    bool ok = false;
    if (code == 200)
    {
        int sz = http.getSize();
        if (sz > (int)cap)
        {
            code = -2; /* too large */
        }
        else
        {
            body = http.getString();
            ok = body.length() > 0 && body.length() <= cap;
            if (body.length() > cap) code = -2;
        }
    }
    http.end();
    return ok;
}

/* ---------- 存储 ---------- */
static void slotPath(int slot, char *out, size_t cap)
{
    snprintf(out, cap, POD_DIR "/f%d.bin", slot);
}

static bool readSlotHeader(int slot, char *title, size_t tcap, char *url, size_t ucap, uint16_t *cnt, uint32_t *saved)
{
    char path[24];
    slotPath(slot, path, sizeof(path));
    File f = LittleFS.open(path, "r");
    if (!f) return false;
    uint8_t h[POD_HDR_SIZE];
    bool ok = f.read(h, POD_HDR_SIZE) == POD_HDR_SIZE;
    f.close();
    if (!ok || memcmp(h, POD_MAGIC, 4) != 0 || h[4] != POD_VER) return false;
    if (cnt) *cnt = (uint16_t)(h[6] | (h[7] << 8));
    if (saved) *saved = (uint32_t)h[8] | ((uint32_t)h[9] << 8) | ((uint32_t)h[10] << 16) | ((uint32_t)h[11] << 24);
    if (title && tcap) { memcpy(title, h + 12, PODSUB_FEED_TITLE_MAX); title[tcap - 1] = 0; }
    if (url && ucap) { memcpy(url, h + 12 + PODSUB_FEED_TITLE_MAX, PODSUB_URL_MAX + 1); url[ucap - 1] = 0; }
    return true;
}

static bool writeSlot(int slot, const char *title, const char *url, const PodEpRec *eps, int n)
{
    char tmp[24], dst[24];
    snprintf(tmp, sizeof(tmp), POD_DIR "/f%d.tmp", slot);
    slotPath(slot, dst, sizeof(dst));
    File f = LittleFS.open(tmp, "w");
    if (!f) return false;
    uint8_t h[POD_HDR_SIZE] = {0};
    memcpy(h, POD_MAGIC, 4);
    h[4] = POD_VER;
    h[6] = (uint8_t)(n & 0xFF);
    h[7] = (uint8_t)((n >> 8) & 0xFF);
    uint32_t now = (uint32_t)time(nullptr);
    h[8] = (uint8_t)now; h[9] = (uint8_t)(now >> 8); h[10] = (uint8_t)(now >> 16); h[11] = (uint8_t)(now >> 24);
    snprintf((char *)h + 12, PODSUB_FEED_TITLE_MAX, "%s", title ? title : "");
    snprintf((char *)h + 12 + PODSUB_FEED_TITLE_MAX, PODSUB_URL_MAX + 1, "%s", url ? url : "");
    bool ok = f.write(h, POD_HDR_SIZE) == POD_HDR_SIZE;
    if (ok)
        for (int i = 0; i < n; i++)
            if (f.write((const uint8_t *)&eps[i], POD_REC_SIZE) != POD_REC_SIZE) { ok = false; break; }
    f.close();
    if (!ok) { LittleFS.remove(tmp); return false; }
    if (LittleFS.exists(dst)) LittleFS.remove(dst);
    if (!LittleFS.rename(tmp, dst)) { LittleFS.remove(tmp); return false; }
    return true;
}

static void loadView(void)
{
    s_feeds = 0;
    s_eps = 0;
    for (int i = 0; i < PODSUB_FEED_MAX; i++)
    {
        s_used[i] = false;
        s_feedTitle[i][0] = 0;
        s_feedUrl[i][0] = 0;
        s_feedCount[i] = 0;
        s_feedSaved[i] = 0;
        s_slotOf[i] = (uint8_t)i;
    }
    /* 2.25.3：扫描全部槽位、跳过空洞（原「遇空槽即停」会让中间 feed 失败遮蔽后继）。
     * feed 序=dense 序号；物理槽位记入 s_slotOf。 */
    for (int slot = 0; slot < PODSUB_FEED_MAX; slot++)
    {
        char t[PODSUB_FEED_TITLE_MAX] = {0};
        char u[PODSUB_URL_MAX + 1] = {0};
        uint16_t cnt = 0;
        uint32_t saved = 0;
        if (!readSlotHeader(slot, t, sizeof(t), u, sizeof(u), &cnt, &saved))
            continue;
        if (!t[0] && !u[0])
            continue; /* 空占位/未用槽 */
        int i = s_feeds;
        s_slotOf[i] = (uint8_t)slot;
        snprintf(s_feedTitle[i], sizeof(s_feedTitle[i]), "%s", t);
        snprintf(s_feedUrl[i], sizeof(s_feedUrl[i]), "%s", u);
        s_feedCount[i] = cnt;
        s_feedSaved[i] = saved;
        s_used[i] = true;
        s_feeds++;
        s_eps += cnt;
    }
}

/* ---------- 清单 ---------- */
static bool parseListText(const char *txt, size_t len, char urls[PODSUB_FEED_MAX][PODSUB_URL_MAX + 1], int *n, int *totalValid)
{
    *n = 0;
    if (totalValid) *totalValid = 0;
    size_t i = 0;
    if (len >= 3 && (uint8_t)txt[0] == 0xEF && (uint8_t)txt[1] == 0xBB && (uint8_t)txt[2] == 0xBF) i = 3;
    while (i < len)
    {
        size_t e = i;
        while (e < len && txt[e] != '\n' && txt[e] != '\r') e++;
        size_t a = i, b = e;
        while (a < b && (txt[a] == ' ' || txt[a] == '\t')) a++;
        while (b > a && (txt[b - 1] == ' ' || txt[b - 1] == '\t')) b--;
        if (b > a && txt[a] != '#')
        {
            size_t l = b - a;
            if (l <= PODSUB_URL_MAX &&
                (l > 7 && !strncmp(txt + a, "http://", 7) || l > 8 && !strncmp(txt + a, "https://", 8)))
            {
                if (totalValid) (*totalValid)++; /* 全量有效行数（含超出 FEED_MAX 的被丢弃行——截断反馈用） */
                if (*n < PODSUB_FEED_MAX)
                {
                    memcpy(urls[*n], txt + a, l);
                    urls[*n][l] = 0;
                    (*n)++;
                }
            }
        }
        i = e + 1;
    }
    return *n > 0;
}

static bool fetchList(String &body, size_t cap, int &code)
{
    /* 数据源二选一（IA 重排 2026-11-15）：显式模式位优先于 s_url 隐式判定——
     * mode=local 时即使 URL 非空也读本地副本（URL 保留但停用） */
    if (s_url[0] && s_srcMode != 1)
    {
        if (!httpGet(s_url, cap, body, code)) return false;
        return true;
    }
    File f = LittleFS.open(POD_DIR "/subs.txt", "r");
    if (!f) { code = -3; return false; }
    size_t n = f.size();
    if (n == 0 || n > cap) { f.close(); code = -2; return false; }
    char *buf = (char *)malloc(n + 1);
    if (!buf) { f.close(); code = -1; return false; }
    size_t got = f.read((uint8_t *)buf, n);
    f.close();
    buf[got] = 0;
    body = String(buf);
    free(buf);
    return got > 0;
}

/* ---------- 刷新 ---------- */
/* 2.26.49：喜马专辑路径删除后 deadline/feedBudget 不再使用（预算收敛在 sync_once 一层） */
static bool refreshOne(int slot, const char *feedUrl, const String &rss)
{
    PodEpRec *eps = (PodEpRec *)heap_caps_malloc(PODSUB_EP_MAX * POD_REC_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!eps) return false;
    char title[PODSUB_FEED_TITLE_MAX] = {0};
    int n = parseRss(rss.c_str(), rss.length(), eps, PODSUB_EP_MAX, title, sizeof(title));
    /* 2.26.49 喜马解析器已废弃（B 方案 §4.8）：设备端专辑页解析退役，RSS 解析
     * 失败（-1=非 RSS / 0=残缺，注意 n<=0 三态契约）且链接是喜马专辑页 →
     * 只给明确指引不再本机解析——专辑内容改由网站预解析下发（mode 2）。 */
    if (n <= 0 && podsubParseXimalayaAlbumId(feedUrl))
    {
        snprintf(s_msg, sizeof(s_msg), "%s", "喜马专辑请用网站解析下发");
        LOG_PRINTF("[pod] feed%d ximalaya album -> use web parse: %.80s\n", slot, feedUrl);
        heap_caps_free(eps);
        return false;
    }
    bool ok = n > 0;
    if (ok)
    {
        if (!title[0])
        {
            const char *h = strstr(feedUrl, "://");
            snprintf(title, sizeof(title), "%s", h ? h + 3 : "播客");
            char *dot = strchr(title, '/');
            if (dot) *dot = 0;
        }
        utf8Clip(title, PODSUB_FEED_TITLE_MAX);
        ok = writeSlot(slot, title, feedUrl, eps, n);
    }
    heap_caps_free(eps);
    if (ok)
    {
        snprintf(s_feedTitle[slot], sizeof(s_feedTitle[slot]), "%s", title);
        snprintf(s_feedUrl[slot], sizeof(s_feedUrl[slot]), "%s", feedUrl);
        s_feedCount[slot] = (uint16_t)n;
        s_feedSaved[slot] = (uint32_t)time(nullptr);
        s_used[slot] = true;
        LOG_PRINTF("[pod] feed%d OK: %s (%d eps)\n", slot, title, n);
    }
    else
        LOG_PRINTF("[pod] feed%d FAIL: %s\n", slot, feedUrl);
    return ok;
}

void podsub_init(void)
{
    Preferences p;
    if (p.begin("podsub", true))
    {
        String u = p.getString("url", "");
        snprintf(s_url, sizeof(s_url), "%s", u.c_str());
        s_lastAt = p.getUInt("lastAt", 0);
        s_lastOk = p.getUChar("ok", 0) != 0;
        s_feeds = p.getUShort("feeds", 0);
        s_eps = p.getUShort("eps", 0);
        String m = p.getString("msg", "");
        snprintf(s_msg, sizeof(s_msg), "%s", m.c_str());
        /* 数据源模式钳位（B 方案 P0-1）：0/1/2 合法，其余回 0（读一次存变量） */
        uint8_t nv = p.getUChar("mode", 0);
        s_srcMode = (nv <= 2) ? nv : 0;
        p.end();
    }
    LittleFS.mkdir(POD_DIR);
    loadView();
    loadAllNames(); /* 名称一次性入 PSRAM（UI 渲染零 LittleFS） */
}

uint8_t podsub_get_mode(void) { return s_srcMode; }

void podsub_set_mode(uint8_t mode)
{
    if (mode > 2) mode = 0; /* B 方案 P0-1：2=预解析清单（RC 页下发），越界回 0 */
    if (s_srcMode == mode) return;
    s_srcMode = mode;
    Preferences p;
    if (p.begin("podsub", false))
    {
        p.putUChar("mode", s_srcMode);
        p.end();
    }
}

void podsub_save_url_local(void)
{
    /* 存为本地副本（IA 重排 2026-11-15）：请求位→sync_once 内 URL 拉取成功后
     * 原文落盘 /pod/subs.txt + 切 local（异步：podsub_tick 周期消费） */
    if (!s_url[0]) return;
    s_saveLocalReq = true;
    s_reqGen++;
}

bool podsub_get_url(char *buf, size_t cap)
{
    if (!buf || !cap) return false;
    snprintf(buf, cap, "%s", s_url);
    return s_url[0] != 0;
}

static bool podUrlValid(const char *in, char *out, size_t cap, const char **why)
{
    if (!in || !out || cap < 2) { if (why) *why = "internal"; return false; }
    while (*in == ' ' || *in == '\t') in++;
    size_t n = strlen(in);
    while (n && (in[n - 1] == ' ' || in[n - 1] == '\t')) n--;
    if (n == 0) { out[0] = 0; return true; }
    if (n > PODSUB_URL_MAX) { if (why) *why = "over 255 bytes"; return false; }
    if (n < 8 || (strncmp(in, "http://", 7) && strncmp(in, "https://", 8))) { if (why) *why = "lowercase http(s):// required"; return false; }
    for (size_t i = 0; i < n; i++) { unsigned char c = (unsigned char)in[i]; if (c < 0x21 || c > 0x7e) { if (why) *why = "visible ascii only"; return false; } }
    if (n + 1 > cap) { if (why) *why = "internal"; return false; }
    memcpy(out, in, n); out[n] = 0;
    return true;
}

bool podsub_set_url(const char *url, char *err, size_t errCap)
{
    char clean[PODSUB_URL_MAX + 1];
    const char *why = NULL;
    if (!podUrlValid(url, clean, sizeof(clean), &why)) { if (err && errCap) snprintf(err, errCap, "%s", why ? why : "invalid"); return false; }
    snprintf(s_url, sizeof(s_url), "%s", clean);
    snprintf(s_msg, sizeof(s_msg), "%s", clean[0] ? "待刷新" : "未配置");
    Preferences p;
    if (p.begin("podsub", false)) { p.putString("url", s_url); p.putString("msg", s_msg); p.end(); }
    return true;
}

bool podsub_get_local(char *buf, size_t cap)
{
    if (!buf || !cap) return false;
    buf[0] = 0;
    File f = LittleFS.open(POD_DIR "/subs.txt", "r");
    if (!f) return false;
    size_t n = f.size();
    if (n >= cap) n = cap - 1;
    size_t got = f.read((uint8_t *)buf, n);
    f.close();
    buf[got] = 0;
    return got > 0;
}

bool podsub_set_local(const char *text, char *err, size_t errCap)
{
    size_t n = text ? strlen(text) : 0;
    if (n > PODSUB_LOCAL_MAX) { if (err && errCap) snprintf(err, errCap, "over 4KB"); return false; }
    char tmp[24] = POD_DIR "/subs.tmp", dst[24] = POD_DIR "/subs.txt";
    File f = LittleFS.open(tmp, "w");
    if (!f) { if (err && errCap) snprintf(err, errCap, "fs"); return false; }
    bool ok = (n == 0) || f.write((const uint8_t *)text, n) == n;
    f.close();
    if (!ok) { LittleFS.remove(tmp); return false; }
    if (LittleFS.exists(dst)) LittleFS.remove(dst);
    if (!LittleFS.rename(tmp, dst)) { LittleFS.remove(tmp); return false; }
    snprintf(s_msg, sizeof(s_msg), "%s", n ? "待刷新" : "未配置");
    return true;
}

void podsub_request_refresh(void)
{
    s_reqGen++; /* 代际计数：sync_once 消费自己的快照（方案 §4.3） */
    snprintf(s_msg, sizeof(s_msg), "%s", "待刷新");
    netSvcWake();
}
bool podsub_pending(void) { return s_reqGen != s_consGen; }
uint32_t podsub_req_gen(void) { return s_reqGen; } /* 强制刷新结算快照用 */
bool podsub_refreshing(void) { return s_refreshing; }
uint32_t podsub_generation(void) { return s_gen; }

/* ---------- 2.26.49 mode 2：预解析清单导入（订阅网站解析下发方案 §4.2） ----------
 * 数据流：网站（OTA-Manager）解析喜马/RSS → 设备端纯文本 /pod/prepared.txt
 * （#PODPREP/#F/E 协议见 PodSubPreLogic.h）→ 本函数流式按行读 → writeSlot。
 * 内存：8KB 行缓冲 + 单 feed eps 数组 512×624=312KB，全 PSRAM 堆分配（不全文
 * 读入——512KB 连续分配在碎片下必败）；两遍法：先计数校验+容量预检，再写槽。 */
#define POD_PRE_LINE_BUF 8192
#define POD_PRE_TOTAL_MAX 2048
#define POD_PRE_WORST_SLOT (POD_HDR_SIZE + (uint32_t)PODSUB_EP_MAX * POD_REC_SIZE)

/* 流式行读取器（strip \r\n；超长行丢弃重同步防卡死） */
typedef struct
{
    File f;
    char *buf;
    size_t cap, len, pos;
    bool skipLine, eof, first;
} PodPreReader;

static void preReaderClose(PodPreReader *r)
{
    if (r->f) r->f.close();
    if (r->buf) { heap_caps_free(r->buf); r->buf = NULL; }
}

static bool preReaderOpen(PodPreReader *r, size_t cap, const char *path)
{
    memset(r, 0, sizeof(*r));
    r->buf = (char *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!r->buf) return false;
    r->cap = cap;
    r->f = LittleFS.open(path, "r");
    if (!r->f) { preReaderClose(r); return false; }
    return true;
}

/* 取下一行（终点不含 \n，\r 剥离；BOM 首行剥离）。返回 false=文件读完 */
static bool preReaderNext(PodPreReader *r, char **line)
{
    for (;;)
    {
        char *nl = (char *)memchr(r->buf + r->pos, '\n', r->len - r->pos);
        if (nl)
        {
            size_t start = r->pos;
            size_t l = (size_t)(nl - (r->buf + start));
            r->pos = start + l + 1;
            if (r->skipLine) { r->skipLine = false; continue; }
            if (l && r->buf[start + l - 1] == '\r') l--;
            r->buf[start + l] = 0;
            char *s = r->buf + start;
            if (r->first)
            {
                r->first = false;
                if ((uint8_t)s[0] == 0xEF && (uint8_t)s[1] == 0xBB && (uint8_t)s[2] == 0xBF) s += 3;
            }
            *line = s;
            return true;
        }
        if (r->skipLine)
        {
            r->pos = 0;
            r->len = 0; /* 丢弃继续找下一个 \n */
        }
        else
        {
            memmove(r->buf, r->buf + r->pos, r->len - r->pos);
            r->len -= r->pos;
            r->pos = 0;
            if (r->len + 1 >= r->cap)
            {
                /* 超 8KB 的行=协议外内容（脏数据）：整行丢弃重同步 */
                r->len = 0;
                r->skipLine = true;
                LOG_PRINTF("[pod] prep: overlong line dropped\n");
            }
        }
        if (r->eof)
        {
            if (r->skipLine || r->len == 0) return false;
            r->buf[r->len] = 0; /* 无换行尾巴作为末行 */
            size_t l = r->len;
            r->len = 0;
            if (l && r->buf[l - 1] == '\r') r->buf[l - 1] = 0;
            char *s = r->buf;
            if (r->first)
            {
                r->first = false;
                if ((uint8_t)s[0] == 0xEF && (uint8_t)s[1] == 0xBB && (uint8_t)s[2] == 0xBF) s += 3;
            }
            *line = s;
            return true;
        }
        size_t got = r->f.read((uint8_t *)r->buf + r->len, r->cap - 1 - r->len);
        if (got == 0) r->eof = true;
        else r->len += got;
    }
}

/* 单 feed 收尾：1=已落槽（占用一个槽号）；0=空 feed 不落槽不占号；-1=写槽失败 */
static int preFlushFeed(int slot, const char *title, const PodEpRec *eps, int n)
{
    if (n <= 0) return 0;
    char t[PODSUB_FEED_TITLE_MAX];
    snprintf(t, sizeof(t), "%s", (title && title[0]) ? title : "");
    if (!t[0]) snprintf(t, sizeof(t), "订阅 %d", slot + 1);
    utf8Clip(t, PODSUB_FEED_TITLE_MAX);
    if (!writeSlot(slot, t, "", eps, n))
    {
        LOG_PRINTF("[pod] prep feed%d write FAIL: %s\n", slot, t);
        return -1;
    }
    snprintf(s_feedTitle[slot], sizeof(s_feedTitle[slot]), "%s", t);
    s_feedUrl[slot][0] = 0; /* 预解析清单无 feed 源 URL（集 URL 已是直链） */
    s_feedCount[slot] = (uint16_t)n;
    s_feedSaved[slot] = (uint32_t)time(nullptr);
    s_used[slot] = true;
    LOG_PRINTF("[pod] prep feed%d OK: %s (%d eps)\n", slot, t, n);
    return 1;
}

static bool importPrepared(void)
{
    s_refreshing = true;
    s_prog.stage = SUB_STAGE_PARSE;
    s_prog.got = 0;
    s_prog.total = 0;
    s_prog.result = SUB_OK;
    snprintf(s_msg, sizeof(s_msg), "%s", "导入中");

    bool any = false, allOk = true;
    int slot = 0, skipped = 0;
    PodEpRec *eps = NULL;
    PodPreReader rd;
    /* 失败出口统一收口（2.26.51 真机验收发现：fail 早退不落 NVS → cfg 的
     * podLastOk 残留上次成功值 true，页面判「下发完成：清单无有效集数」话术错位） */
    auto preFailExit = [&]() {
        s_refreshing = false;
        s_lastOk = false;
        Preferences p;
        if (p.begin("podsub", false))
        {
            p.putUChar("ok", 0);
            p.putString("msg", s_msg);
            p.end();
        }
        return false;
    };

    if (!LittleFS.exists(PODSUB_PREPARED_PATH))
    {
        snprintf(s_msg, sizeof(s_msg), "%s", "无预解析清单");
        s_prog.result = SUB_ERR_NO_URL;
        return preFailExit();
    }

    /* ===== 第一遍：计数+格式校验+容量预检（方案两遍法） ===== */
    if (!preReaderOpen(&rd, POD_PRE_LINE_BUF, PODSUB_PREPARED_PATH))
    {
        snprintf(s_msg, sizeof(s_msg), "%s", "导入失败(内存)");
        s_prog.result = SUB_ERR_MEM_PSRAM;
        return preFailExit();
    }
    int epCount[PODSUB_FEED_MAX] = {0};
    int feedsSeen = 0, totalEps = 0, feedIdx = -1, curEps = 0;
    bool magicSeen = false, fail = false;
    char *line;
    while (!fail && preReaderNext(&rd, &line))
    {
        switch (podpreClassify(line))
        {
        case POD_PRE_LINE_MAGIC:
            if (!magicSeen && !podpreMagicOk(line))
            {
                snprintf(s_msg, sizeof(s_msg), "%s", "清单格式无效");
                s_prog.result = SUB_ERR_PARSE;
                fail = true;
            }
            magicSeen = true;
            break;
        case POD_PRE_LINE_FEED:
            if (!magicSeen)
            {
                snprintf(s_msg, sizeof(s_msg), "%s", "清单格式无效");
                s_prog.result = SUB_ERR_PARSE;
                fail = true;
                break;
            }
            if (feedIdx >= 0 && feedIdx < PODSUB_FEED_MAX)
                epCount[feedIdx] = curEps; /* 上一 feed 收账 */
            feedIdx++;
            curEps = 0;
            feedsSeen++;
            break;
        case POD_PRE_LINE_EP:
            if (!magicSeen || feedIdx < 0 || feedIdx >= PODSUB_FEED_MAX || curEps >= PODSUB_EP_MAX)
            {
                skipped++;
                break;
            }
            if (totalEps >= POD_PRE_TOTAL_MAX)
            {
                snprintf(s_msg, sizeof(s_msg), "超总集数上限%d", POD_PRE_TOTAL_MAX);
                s_prog.result = SUB_ERR_PARSE;
                fail = true;
                break;
            }
            curEps++;
            totalEps++;
            break;
        default:
            break;
        }
    }
    if (!fail && !magicSeen)
    {
        snprintf(s_msg, sizeof(s_msg), "%s", "清单格式无效");
        s_prog.result = SUB_ERR_PARSE;
        fail = true;
    }
    if (!fail && feedIdx >= 0 && feedIdx < PODSUB_FEED_MAX)
        epCount[feedIdx] = curEps; /* 末 feed 收账 */
    if (!fail && totalEps == 0)
    {
        snprintf(s_msg, sizeof(s_msg), "%s", "清单无有效集数");
        s_prog.result = SUB_ERR_PARSE;
        fail = true;
    }
    if (!fail)
    {
        /* 空间预检：新槽实际体积 + 最坏单槽 tmp 余量（writeSlot 的 tmp→rename 窗口
         * 里 tmp+dst 并存）；旧槽在写点后逐个清（≥slot 段），空间只紧不松 */
        uint32_t needed = 0;
        for (int i = 0; i < PODSUB_FEED_MAX && i < feedsSeen; i++)
            if (epCount[i] > 0) needed += POD_HDR_SIZE + (uint32_t)epCount[i] * POD_REC_SIZE;
        uint32_t freeB = (uint32_t)(LittleFS.totalBytes() - LittleFS.usedBytes());
        if (freeB < needed + POD_PRE_WORST_SLOT)
        {
            snprintf(s_msg, sizeof(s_msg), "%s", "空间不足导入中止");
            s_prog.result = SUB_ERR_PARSE;
            fail = true;
            LOG_PRINTF("[pod] prep: free=%u needed=%u\n", (unsigned)freeB, (unsigned)needed);
        }
        LOG_PRINTF("[pod] prep count: feeds=%d eps=%d skipped=%d needed=%u free=%u\n",
                   feedsSeen, totalEps, skipped, (unsigned)needed,
                   (unsigned)(LittleFS.totalBytes() - LittleFS.usedBytes()));
    }
    preReaderClose(&rd);
    if (fail)
    {
        return preFailExit();
    }

    /* ===== 第二遍：逐 feed 写槽 ===== */
    eps = (PodEpRec *)heap_caps_malloc(PODSUB_EP_MAX * POD_REC_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!eps)
    {
        snprintf(s_msg, sizeof(s_msg), "%s", "导入失败(内存)");
        s_prog.result = SUB_ERR_MEM_PSRAM;
        return preFailExit();
    }
    int toWrite = 0;
    for (int i = 0; i < PODSUB_FEED_MAX && i < feedsSeen; i++)
        if (epCount[i] > 0) toWrite++;
    s_prog.total = toWrite;
    s_prog.stage = SUB_STAGE_APPLY;

    char curTitle[PODSUB_FEED_TITLE_MAX] = {0};
    feedIdx = -1;
    curEps = 0;
    if (!preReaderOpen(&rd, POD_PRE_LINE_BUF, PODSUB_PREPARED_PATH))
    {
        heap_caps_free(eps);
        snprintf(s_msg, sizeof(s_msg), "%s", "导入失败(内存)");
        s_prog.result = SUB_ERR_MEM_PSRAM;
        return preFailExit();
    }
    while (preReaderNext(&rd, &line))
    {
        PodPreLineType t = podpreClassify(line);
        if (t == POD_PRE_LINE_FEED)
        {
            /* 上一 feed 收尾 */
            if (feedIdx >= 0 && feedIdx < PODSUB_FEED_MAX && curEps > 0)
            {
                int w = preFlushFeed(slot, curTitle, eps, curEps);
                if (w < 0)
                    allOk = false;
                else if (w > 0)
                {
                    any = true;
                    slot++;
                    s_prog.got = slot;
                }
                curEps = 0;
            }
            curTitle[0] = 0;
            podpreParseFeed(line, curTitle, sizeof(curTitle));
            feedIdx++;
            curEps = 0;
        }
        else if (t == POD_PRE_LINE_EP && feedIdx >= 0 && feedIdx < PODSUB_FEED_MAX &&
                 curEps < PODSUB_EP_MAX)
        {
            PodEpRec *rec = &eps[curEps];
            memset(rec, 0, sizeof(*rec));
            if (podpreParseEp(line, rec->url, sizeof(rec->url), rec->title, sizeof(rec->title),
                              &rec->duration))
                curEps++;
            /* 解析失败行在第一遍已计入 skipped，这里静默跳过保持两遍一致 */
        }
    }
    preReaderClose(&rd);
    /* 最后一个 feed 收尾 */
    if (feedIdx >= 0 && feedIdx < PODSUB_FEED_MAX && curEps > 0)
    {
        int w = preFlushFeed(slot, curTitle, eps, curEps);
        if (w < 0)
            allOk = false;
        else if (w > 0)
        {
            any = true;
            slot++;
            s_prog.got = slot;
        }
    }
    if (eps) { heap_caps_free(eps); eps = NULL; }

    /* 清掉本次清单外的旧槽（≥slot 段，方案 §4.2） */
    for (int i = slot; i < PODSUB_FEED_MAX; i++)
    {
        char p[24];
        slotPath(i, p, sizeof(p));
        if (LittleFS.exists(p)) LittleFS.remove(p);
        s_used[i] = false;
        s_feedCount[i] = 0;
        s_feedTitle[i][0] = 0;
        s_feedUrl[i][0] = 0;
    }

    /* 收尾（与 RSS 路径 done 段同账）：视图/名称缓存/代际/NVS/进度 */
    loadView();
    loadAllNames();
    s_lastAt = (uint32_t)time(nullptr);
    s_lastOk = allOk && any;
    if (any && allOk) snprintf(s_msg, sizeof(s_msg), "%d主题%d集", s_feeds, s_eps);
    else if (any) snprintf(s_msg, sizeof(s_msg), "部分成功 %d主题%d集", s_feeds, s_eps);
    else snprintf(s_msg, sizeof(s_msg), "%s", "导入失败");
    if (skipped > 0)
    {
        char cut[24];
        snprintf(cut, sizeof(cut), "+%d行弃", skipped);
        size_t l = strlen(s_msg);
        if (l < sizeof(s_msg) - 1)
            snprintf(s_msg + l, sizeof(s_msg) - l, "%s", cut);
    }
    s_prog.result = any ? SUB_OK : (s_prog.result != SUB_OK ? s_prog.result : SUB_ERR_PARSE);
    s_refreshing = false;
    if (any) s_gen++;
    Preferences p;
    if (p.begin("podsub", false))
    {
        p.putUInt("lastAt", s_lastAt);
        p.putUChar("ok", s_lastOk ? 1 : 0);
        p.putUShort("feeds", (uint16_t)s_feeds);
        p.putUShort("eps", (uint16_t)s_eps);
        p.putString("msg", s_msg);
        p.end();
    }
    LOG_PRINTF("[pod] import %s: %s (%d feeds %d eps skipped=%d)\n",
               s_lastOk ? "OK" : "PART", s_msg, s_feeds, s_eps, skipped);
    LOG_PRINTF("[pod] stack hwm=%u\n", (unsigned)uxTaskGetStackHighWaterMark(NULL));
    return s_lastOk;
}

bool podsub_sync_once(void)
{
    /* 2.26.49 代际计数入口（方案 §4.3）：快照 gen0，终态消费；运行中新增请求
     * （gen>gen0）不被本次吞掉，下轮继续 */
    uint32_t gen0 = s_reqGen;
    if (gen0 == s_consGen) return true;
    s_prog.stage = SUB_STAGE_CONNECT;
    s_prog.got = 0;
    s_prog.total = 0;
    s_prog.result = SUB_OK;
    /* mode 2：预解析清单导入——零网络，置于 URL/WiFi/OTA 三道门之前
     * （方案 §4.2；断网/仓空/OTA 升级期都要能导入本地文件） */
    if (s_srcMode == 2)
    {
        bool ok = importPrepared();
        s_consGen = gen0;
        return ok;
    }
    if (!s_url[0] && !LittleFS.exists(POD_DIR "/subs.txt"))
    {
        s_consGen = gen0;
        s_prog.result = SUB_ERR_NO_URL;
        return true;
    }
    if (WiFi.status() != WL_CONNECTED)
    {
        s_prog.result = SUB_ERR_WIFI;
        return false; /* 瞬态：不消费代际，下轮重试 */
    }
    if (ota_busy())
    {
        s_prog.result = SUB_ERR_OTA;
        return false; /* 瞬态：不消费代际，下轮重试 */
    }

    s_refreshing = true;
    uint32_t deadlineMs = millis() + s_budgetMs; /* 2.25.3 全程预算（强制模式可收紧） */
    snprintf(s_msg, sizeof(s_msg), "%s", "刷新中");
    bool any = false, allOk = true, listOk = false;
    int code = -1;

    String list;
    /* 2.26.17 FEED_MAX 4→16：feeds 数组 4KB 移堆（PSRAM）——栈放不下（sync 任务
     * 14336，HWM 已 7.5K）；parseListText 全量计数后对超出 FEED_MAX 的清单行
     * 给截断反馈（不再静默丢弃，用户 13 源 audiobookshelf 只进 4 案） */
    char(*feeds)[PODSUB_URL_MAX + 1] =
        (char(*)[PODSUB_URL_MAX + 1])heap_caps_malloc(PODSUB_FEED_MAX * (PODSUB_URL_MAX + 1),
                                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int fn = 0;
    int fnTotal = 0; /* 清单有效 feed 总行数（含超限被丢弃行） */
    if (!feeds)
    {
        snprintf(s_msg, sizeof(s_msg), "%s", "内存不足(清单缓冲)");
        s_prog.result = SUB_ERR_MEM_PSRAM;
        s_refreshing = false;
        s_consGen = gen0;
        return false;
    }
    if (fetchList(list, POD_LIST_MAX, code))
    {
        /* 存为本地副本消费点（IA 重排 2026-11-15）：URL 拉取原文落盘+切 local */
        if (s_saveLocalReq)
        {
            s_saveLocalReq = false;
            File lf = LittleFS.open(PODSUB_LOCAL_PATH, "w");
            if (lf)
            {
                lf.print(list);
                lf.close();
                s_srcMode = 1;
                Preferences p;
                if (p.begin("podsub", false)) { p.putUChar("mode", 1); p.end(); }
            }
        }
        const char *t = list.c_str();
        while (*t == ' ' || *t == '\t' || *t == '\r' || *t == '\n') t++;
        if (*t == '<')
        {
            /* 地址本身是 RSS：单 feed，直接解析已取回正文 */
            snprintf(feeds[0], sizeof(feeds[0]), "%s", s_url[0] ? s_url : "local");
            fn = 1;
            listOk = true;
            if (s_url[0])
            {
                bool ok = refreshOne(0, s_url, list);
                any = any || ok;
                allOk = allOk && ok;
            }
            else
            {
                allOk = false;
            }
            list = String();
            /* local RSS 文本不作为单 feed 处理（无 URL 可存）；仅 URL 形态支持 */
            goto done;
        }
        listOk = parseListText(list.c_str(), list.length(), feeds, &fn, &fnTotal);
        if (listOk)
        {
            s_prog.total = fn;
            s_prog.stage = SUB_STAGE_DOWNLOAD;
        }
    }
    list = String();
    if (!listOk)
    {
        snprintf(s_msg, sizeof(s_msg), "清单无效(HTTP %d)", code);
        s_prog.result = SUB_ERR_PARSE;
        allOk = false;
        goto done;
    }

    for (int i = 0; i < fn; i++)
    {
        s_prog.got = i; /* feed 进度（UI=15+55*done/total） */
        /* 2.26.49：裸喜马专辑页不再本机解析（B 方案 §4.8）——不白拉 HTML，
         * 直接给指引并按失败计（refreshOne 里的提示只覆盖 .xml 兜底路径） */
        if (podsubParseXimalayaAlbumId(feeds[i]) && !podsubUrlHasXmlSuffix(feeds[i]))
        {
            snprintf(s_msg, sizeof(s_msg), "%s", "喜马专辑请用网站解析下发");
            LOG_PRINTF("[pod] feed%d bare album -> web parse: %.80s\n", i, feeds[i]);
            allOk = false;
            s_prog.got = i + 1;
            continue;
        }
        uint32_t remain = (int32_t)(deadlineMs - millis()) > 0 ? (deadlineMs - millis()) : 0;
        if (remain < 3000)
        {
            LOG_PRINTF("[pod] budget out before feed %d\n", i);
            allOk = false;
            break;
        }
        String rss;
        int rc = -1;
        if (!httpGet(feeds[i], POD_RSS_MAX, rss, rc))
        {
            LOG_PRINTF("[pod] rss fail %d http=%d\n", i, rc);
            allOk = false;
            s_prog.got = i + 1;
            continue;
        }
        bool ok = refreshOne(i, feeds[i], rss);
        rss = String();
        any = any || ok;
        allOk = allOk && ok;
        s_prog.got = i + 1;
    }
    /* 清掉本次清单外的旧槽 */
    for (int i = fn; i < PODSUB_FEED_MAX; i++)
    {
        char p[24];
        slotPath(i, p, sizeof(p));
        if (LittleFS.exists(p)) LittleFS.remove(p);
        s_used[i] = false;
        s_feedCount[i] = 0;
        s_feedTitle[i][0] = 0;
        s_feedUrl[i][0] = 0;
    }

done:
    s_prog.stage = SUB_STAGE_APPLY;
    loadView();
    loadAllNames(); /* 换版后重建名称缓存（PSRAM） */
    s_lastAt = (uint32_t)time(nullptr);
    s_lastOk = allOk && any;
    if (any && allOk) snprintf(s_msg, sizeof(s_msg), "%d主题%d集", s_feeds, s_eps);
    else if (any) snprintf(s_msg, sizeof(s_msg), "部分成功 %d主题%d集", s_feeds, s_eps);
    else if (s_msg[0] == 0) snprintf(s_msg, sizeof(s_msg), "%s", "刷新失败");
    /* 2.26.17 截断反馈（用户 13 源 audiobookshelf 只进 4 案）：清单有效行数超
     * FEED_MAX 时结果消息明示丢弃数——「静默消失」不再发生。s_msg 余量：64B 缓冲
     * 截断由 snprintf 兜底（s_msg[64]；「部分成功 16主题560集+9源超上限弃」≈33×3B+12B 超限
     * → 精简形态「+N源弃」） */
    if (fnTotal > fn)
    {
        char cut[24];
        snprintf(cut, sizeof(cut), "+%d源超上限弃", fnTotal - fn);
        size_t l = strlen(s_msg);
        if (l < sizeof(s_msg) - 1)
            snprintf(s_msg + l, sizeof(s_msg) - l, "%s", cut);
        LOG_PRINTF("[pod] list truncated: %d valid feeds, cap=%d, dropped=%d\n",
                      fnTotal, PODSUB_FEED_MAX, fnTotal - fn);
    }
    if (feeds)
        heap_caps_free(feeds); /* 2.26.17：清单缓冲移堆（sync 任务栈放不下 4KB） */
    s_prog.result = any ? SUB_OK : (s_prog.result != SUB_OK ? s_prog.result : SUB_ERR_HTTP);
    s_consGen = gen0; /* 代际消费：只吃本次快照，运行中新增请求留给下轮 */
    s_refreshing = false;
    if (any) s_gen++;
    Preferences p;
    if (p.begin("podsub", false))
    {
        p.putUInt("lastAt", s_lastAt);
        p.putUChar("ok", s_lastOk ? 1 : 0);
        p.putUShort("feeds", (uint16_t)s_feeds);
        p.putUShort("eps", (uint16_t)s_eps);
        p.putString("msg", s_msg);
        p.end();
    }
    LOG_PRINTF("[pod] refresh %s: %s (%d feeds %d eps)\n", s_lastOk ? "OK" : "PART", s_msg, s_feeds, s_eps);
    LOG_PRINTF("[pod] stack hwm=%u\n", (unsigned)uxTaskGetStackHighWaterMark(NULL));
    return s_lastOk;
}

bool podsub_info(char *msg, size_t cap, int *feeds, int *eps, bool *lastOk, uint32_t *lastAt)
{
    if (msg && cap) snprintf(msg, cap, "%s", s_msg);
    if (feeds) *feeds = s_feeds;
    if (eps) *eps = s_eps;
    if (lastOk) *lastOk = s_lastOk;
    if (lastAt) *lastAt = s_lastAt;
    /* mode 2（B 方案 §4.4）：订阅"已配置"判据=模式本身（prepared.txt 缺失也返回
     * true，feeds=0 → 设置页显示「无数据」，RC 页提供退出按钮）；文件存在性由
     * cfg GET 的 podPrepared 字段单独表达 */
    if (s_srcMode == 2) return true;
    return s_url[0] != 0 || LittleFS.exists(POD_DIR "/subs.txt");
}

/* ---------- 访问器 ---------- */
int podsub_feed_count(void) { return s_feeds; }
const char *podsub_feed_name(int feed) { return (feed >= 0 && feed < s_feeds) ? s_feedTitle[feed] : ""; }
int podsub_feed_ep_count(int feed) { return (feed >= 0 && feed < s_feeds) ? s_feedCount[feed] : 0; }

/* 启动/刷新后一次性装载全部 feed 标题到 PSRAM（最多 4×512×96≈196KB）。
 * UI 列表渲染只读常驻缓存，绝不在页面创建窗/LVGL 线程里开 LittleFS
 * （真机 2.25.0 首测：进播客页时 low-heap fopen 触发 abort 重启）。 */
static void loadAllNames(void)
{
    for (int i = 0; i < PODSUB_FEED_MAX; i++)
    {
        if (s_nameCache[i]) { heap_caps_free(s_nameCache[i]); s_nameCache[i] = NULL; }
        s_nameCacheN[i] = 0;
        if (!s_used[i] || s_feedCount[i] == 0) continue;
        int n = s_feedCount[i];
        char *cache = (char *)heap_caps_malloc((size_t)n * PODSUB_TITLE_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!cache) continue;
        char path[24];
        slotPath(s_slotOf[i], path, sizeof(path)); /* 2.25.3：dense feed → 物理槽 */
        File f = LittleFS.open(path, "r");
        if (!f) { heap_caps_free(cache); continue; }
        int gotN = 0;
        for (int k = 0; k < n; k++)
        {
            uint32_t off = POD_HDR_SIZE + (uint32_t)k * POD_REC_SIZE;
            if (!f.seek(off)) break;
            size_t got = f.read((uint8_t *)(cache + (size_t)k * PODSUB_TITLE_MAX), PODSUB_TITLE_MAX);
            if (got != PODSUB_TITLE_MAX) break;
            cache[(size_t)k * PODSUB_TITLE_MAX + PODSUB_TITLE_MAX - 1] = 0;
            gotN++;
        }
        f.close();
        if (gotN < n)
        {
            /* 文件短读：保留已读部分（列表最多显示前 gotN 行），不整块丢 */
            if (gotN == 0) { heap_caps_free(cache); continue; }
        }
        s_nameCache[i] = cache;
        s_nameCacheN[i] = (uint16_t)gotN;
    }
}

bool podsub_preload_feed(int feed)
{
    /* 名称已在 init/refresh 预载。2.26.15：失配自愈——发现「count 有账而名称缓存
     * 缺失」（loadAllNames 刷新尾/开机时瞬时失败：PSRAM 紧/LittleFS 忙）置重载旗
     * 交 podsub_tick() 任务侧重建；本函数仍零 I/O（LVGL 渲染上下文调用，2.25.0
     * 页面窗 fopen abort 铁律）。返回=名称已就绪 */
    if (feed < 0 || feed >= s_feeds) return false;
    if (s_nameCache[feed] != NULL || s_feedCount[feed] == 0) return true;
    s_nameReloadReq = true;
    return false;
}

/* 2.26.15 名称缓存失配自愈消费点：netSvc 主循环（loop()）每拍调用。
 * 刷新进行中不重载（refresh 尾自带 loadAllNames，抢跑会读到半新账）；
 * 重载请求在刷新结束后下一拍兑现，列表下一帧 repaint 即恢复行名 */
void podsub_tick(void)
{
    if (!s_nameReloadReq || s_refreshing || s_reqGen != s_consGen) return;
    s_nameReloadReq = false;
    loadAllNames();
    LOG_PRINTF("[pod] name cache rebuilt (self-heal): f0=%u f1=%u f2=%u\n",
                  (unsigned)(s_nameCache[0] ? s_nameCacheN[0] : 0),
                  (unsigned)(s_nameCache[1] ? s_nameCacheN[1] : 0),
                  (unsigned)(s_nameCache[2] ? s_nameCacheN[2] : 0));
}

const char *podsub_ep_name(int feed, int idx)
{
    if (feed < 0 || feed >= PODSUB_FEED_MAX || !s_nameCache[feed]) return "";
    if (idx < 0 || idx >= s_nameCacheN[feed]) return "";
    return s_nameCache[feed] + (size_t)idx * PODSUB_TITLE_MAX;
}

bool podsub_ep_url(int feed, int idx, char *buf, size_t cap)
{
    if (!buf || !cap) return false;
    buf[0] = 0;
    if (feed < 0 || feed >= s_feeds || idx < 0 || idx >= s_feedCount[feed]) return false;
    /* 悬崖门（rcCurUrl 先例）：newlib fopen 每次 malloc 锁，largest 过小会 abort */
    if (heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) < 1024) return false;
    char path[24];
    slotPath(s_slotOf[feed], path, sizeof(path)); /* 2.25.3：dense feed → 物理槽 */
    File f = LittleFS.open(path, "r");
    if (!f) return false;
    uint32_t off = POD_HDR_SIZE + (uint32_t)idx * POD_REC_SIZE + PODSUB_TITLE_MAX;
    if (!f.seek(off)) { f.close(); return false; }
    size_t got = f.read((uint8_t *)buf, PODSUB_EP_URL_MAX);
    f.close();
    if (got == 0) return false;
    buf[PODSUB_EP_URL_MAX] = 0;
    buf[cap - 1] = 0;
    return buf[0] != 0;
}
#endif /* ARDUINO */
