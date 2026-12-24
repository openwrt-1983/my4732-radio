/**
 * @file RadioSub.cpp
 * @brief 电台目录 TXT 订阅实现（docs/三源订阅化方案.md §4.2/§8）
 */
#if defined(ARDUINO)
#include "LogGate.h" /* 2.26.13 global log gate */

#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <HTTPClient.h>
#include <WiFiClient.h>
#include <LittleFS.h>
#include <time.h>
#include "RadioSub.h"
#include "RadioSubFmt.h" /* 2.25.4：简易 TXT 格式探测/转换（native 可测） */
#include "ConfigStore.h"
#include "NetRadio.h"
#include "OtaAgent.h"

extern "C" void netSvcWake(void); /* main.cpp 公共唤醒（netsvcKick 薄封装） */

static char s_url[RADIO_SUB_URL_MAX + 1];
static char s_msg[64] = {0};
static uint32_t s_lastAt = 0;
static int s_cats = 0, s_stns = 0;
static bool s_lastOk = false;
static volatile bool s_pending = false;
static volatile bool s_refreshing = false;
static uint8_t s_mode = RADIO_SUB_MODE_URL; /* 数据源模式（IA 重排 2026-11-15） */
static volatile bool s_saveToLocal = false; /* 存为本地副本请求（下载成功后原文落盘） */

static bool urlValid(const char *in, char *out, size_t cap, const char **why)
{
    if (!in || !out || cap < 2) { if (why) *why = "internal"; return false; }
    while (*in == ' ' || *in == '\t') in++;
    size_t n = strlen(in);
    while (n && (in[n - 1] == ' ' || in[n - 1] == '\t')) n--;
    if (n == 0) { out[0] = 0; return true; } /* 清除 */
    if (n > RADIO_SUB_URL_MAX) { if (why) *why = "over 255 bytes"; return false; }
    if (n < 8 || (strncmp(in, "http://", 7) != 0 && strncmp(in, "https://", 8) != 0))
    {
        if (why) *why = "lowercase http(s):// required";
        return false;
    }
    for (size_t i = 0; i < n; i++)
    {
        unsigned char c = (unsigned char)in[i];
        if (c < 0x21 || c > 0x7e) { if (why) *why = "visible ascii only"; return false; }
    }
    if (n + 1 > cap) { if (why) *why = "internal"; return false; }
    memcpy(out, in, n);
    out[n] = 0;
    return true;
}

static void saveState(void)
{
    Preferences p;
    if (!p.begin("radiosub", false)) return;
    p.putString("url", s_url);
    p.putUInt("lastAt", s_lastAt);
    p.putUChar("ok", s_lastOk ? 1 : 0);
    p.putUShort("cats", (uint16_t)s_cats);
    p.putUShort("stns", (uint16_t)s_stns);
    p.putString("msg", s_msg);
    p.putUChar("mode", s_mode);
    p.end();
}

void radioSubInit(void)
{
    Preferences p;
    if (!p.begin("radiosub", true)) return;
    String u = p.getString("url", "");
    snprintf(s_url, sizeof(s_url), "%s", u.c_str());
    s_lastAt = p.getUInt("lastAt", 0);
    s_lastOk = p.getUChar("ok", 0) != 0;
    s_cats = p.getUShort("cats", 0);
    s_stns = p.getUShort("stns", 0);
    String m = p.getString("msg", "");
    snprintf(s_msg, sizeof(s_msg), "%s", m.c_str());
    s_mode = p.getUChar("mode", RADIO_SUB_MODE_URL);
    if (s_mode != RADIO_SUB_MODE_LOCAL) s_mode = RADIO_SUB_MODE_URL;
    p.end();
}

uint8_t radioSubGetMode(void) { return s_mode; }

void radioSubSetMode(uint8_t mode)
{
    if (mode != RADIO_SUB_MODE_LOCAL) mode = RADIO_SUB_MODE_URL;
    if (s_mode == mode) return;
    s_mode = mode;
    Preferences p;
    if (p.begin("radiosub", false))
    {
        p.putUChar("mode", s_mode);
        p.end();
    }
}

bool radioSubLocalExists(void)
{
    return LittleFS.exists(RADIO_SUB_LOCAL_PATH);
}

bool radioSubGetUrl(char *buf, size_t cap)
{
    if (!buf || cap == 0) return false;
    snprintf(buf, cap, "%s", s_url);
    return s_url[0] != 0;
}

bool radioSubSetUrl(const char *url, char *err, size_t errCap)
{
    char clean[RADIO_SUB_URL_MAX + 1];
    const char *why = NULL;
    if (!urlValid(url, clean, sizeof(clean), &why))
    {
        if (err && errCap) snprintf(err, errCap, "%s", why ? why : "invalid");
        return false;
    }
    snprintf(s_url, sizeof(s_url), "%s", clean);
    if (!clean[0])
    {
        s_pending = false;
        snprintf(s_msg, sizeof(s_msg), "%s", "未配置");
    }
    else
    {
        snprintf(s_msg, sizeof(s_msg), "%s", "待刷新");
    }
    saveState();
    return true;
}

void radioSubRequestRefresh(void)
{
    if (!s_url[0]) return;
    s_pending = true;
    snprintf(s_msg, sizeof(s_msg), "%s", "待刷新");
    netSvcWake();
}

void radioSubRequestImportLocal(void)
{
    /* 本地模式专用：无 URL 门（IA 重排 2026-11-15——URL 空场景核心链路） */
    s_pending = true;
    snprintf(s_msg, sizeof(s_msg), "%s", "待导入");
    netSvcWake();
}

void radioSubSaveUrlToLocal(void)
{
    /* 存为本地副本：强制 URL 拉取一次，原文落盘 RADIO_SUB_LOCAL_PATH，
     * 切 mode=local；目录导入仍走既有转换链（落盘原文与转换分离）。 */
    if (!s_url[0]) return;
    s_saveToLocal = true;
    s_pending = true;
    snprintf(s_msg, sizeof(s_msg), "%s", "转本地副本");
    netSvcWake();
}

bool radioSubPending(void) { return s_pending; }
bool radioSubRefreshing(void) { return s_refreshing; }

struct RepCtx
{
    char first[48];
    bool has;
};
static void repCb(void *user, const char *line)
{
    RepCtx *c = (RepCtx *)user;
    if (!c || c->has || !line) return;
    c->has = true;
    snprintf(c->first, sizeof(c->first), "%s", line);
}

/* ===== 播放中强制刷新：进度/取消/结算（docs/播放中刷新订阅方案.md §4.4） =====
 * 单写者=同步任务；读方=LVGL 弹窗（150ms 轮询）。 */
static RadioSubProgress s_prog = {SUB_STAGE_CONNECT, 0, 0, SUB_OK, false};

static void progReset(void)
{
    s_prog.stage = SUB_STAGE_CONNECT;
    s_prog.got = 0;
    s_prog.total = 0;
    s_prog.result = SUB_OK;
    s_prog.cancel = false;
}

void radioSubProgressGet(RadioSubProgress *out)
{
    if (out) *out = s_prog;
}

void radioSubCancel(void) { s_prog.cancel = true; }

void radioSubForceSettle(bool ok, const char *msg)
{
    s_pending = false;
    s_refreshing = false;
    s_lastOk = ok;
    if (msg && msg[0])
        snprintf(s_msg, sizeof(s_msg), "%s", msg);
    saveState();
}

/* 下载 sink：HTTPClient::writeToStream 的落点（identity/chunked 均由库处理）。
 * 写满/取消→write 返 0 → HTTPClient 报 HTTPC_ERROR_STREAM_WRITE 中止。
 * 2.26.2：替代 getString() 整包读——增量字节进度 + 256KB 硬上限 + 取消能力。 */
#if defined(ARDUINO)
class SubSink : public Stream
{
  public:
    SubSink(char *buf, size_t cap) : _buf(buf), _cap(cap) {}
    size_t write(uint8_t c) override { return write(&c, 1); }
    size_t write(const uint8_t *data, size_t n) override
    {
        if (s_prog.cancel) return 0; /* 取消：让库侧报短写错误收口 */
        if (_len + n > _cap)
        {
            _overflow = true;
            return 0; /* 超上限：同上 */
        }
        memcpy(_buf + _len, data, n);
        _len += n;
        s_prog.got = (int32_t)_len;
        return n;
    }
    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    void flush() override {}
    size_t length() const { return _len; }
    bool overflowed() const { return _overflow; }

  private:
    char *_buf;
    size_t _cap;
    size_t _len = 0;
    bool _overflow = false;
};
#endif

bool radioSubSyncOnce(void)
{
    if (!s_pending) return true;
    progReset();
    if (!s_url[0])
    {
        s_pending = false;
        s_refreshing = false;
        s_prog.result = SUB_ERR_NO_URL;
        return true;
    }
    if (WiFi.status() != WL_CONNECTED)
    {
        s_prog.result = SUB_ERR_WIFI;
        return false; /* 保持 pending，下轮再来（常规路径语义） */
    }
    if (ota_busy())
    {
        s_prog.result = SUB_ERR_OTA;
        return false;
    }

    s_refreshing = true;
    snprintf(s_msg, sizeof(s_msg), "%s", "刷新中");
    bool ok = false;
    int code = -1;
    {
        HTTPClient http;
        http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
        http.setTimeout(15000);
        http.setUserAgent("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36");
        if (http.begin(String(s_url)))
        {
            http.addHeader("Accept-Encoding", "identity");
            s_prog.stage = SUB_STAGE_CONNECT;
            code = http.GET();
            if (code == 200)
            {
                int sz = http.getSize(); /* Content-Length；<=0=未知（chunked/无头） */
                s_prog.total = sz;
                s_prog.stage = SUB_STAGE_DOWNLOAD;
                if (sz > RADIO_SUB_TXT_MAX)
                {
                    snprintf(s_msg, sizeof(s_msg), "TXT 过大(>%dKB)", RADIO_SUB_TXT_MAX / 1024);
                    s_prog.result = SUB_ERR_PARSE;
                }
                else
                {
                    char *buf = (char *)heap_caps_malloc(RADIO_SUB_TXT_MAX + 1,
                                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                    if (!buf)
                    {
                        snprintf(s_msg, sizeof(s_msg), "%s", "内存不足(下载缓冲)");
                        s_prog.result = SUB_ERR_MEM_PSRAM;
                    }
                    else
                    {
                        SubSink sink(buf, RADIO_SUB_TXT_MAX);
                        int wr = http.writeToStream(&sink); /* 增量写：进度在 write 内上报 */
                        buf[sink.length()] = 0;
                        if (s_prog.cancel)
                        {
                            snprintf(s_msg, sizeof(s_msg), "%s", "已取消");
                            s_prog.result = SUB_ERR_CANCEL;
                        }
                        else if (sink.overflowed())
                        {
                            snprintf(s_msg, sizeof(s_msg), "TXT 过大(>%dKB)", RADIO_SUB_TXT_MAX / 1024);
                            s_prog.result = SUB_ERR_PARSE;
                        }
                        else if (wr <= 0)
                        {
                            snprintf(s_msg, sizeof(s_msg), "%s", "下载失败");
                            s_prog.result = SUB_ERR_HTTP;
                        }
                        else if (sink.length() == 0)
                        {
                            snprintf(s_msg, sizeof(s_msg), "%s", "TXT 为空");
                            s_prog.result = SUB_ERR_HTTP;
                        }
                        else
                        {
                            const char *imp = buf;
                            size_t implen = sink.length();
                            char *conv = NULL;
                            RsfStat rsf = {0, 0, 0};
                            bool convOk = true;
                            s_prog.stage = SUB_STAGE_PARSE;
                            /* 2.25.4：简易格式（#分类 + 名,URL[,0]）旁路转换为 ConfigStore 文本；
                             * 探测=三条件合取（见 RadioSubFmt.h），ConfigStore 文本零改动。 */
                            if (rsfIsSimpleTxt(imp, implen))
                            {
                                conv = (char *)heap_caps_malloc(RSF_OUT_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                                if (!conv)
                                {
                                    snprintf(s_msg, sizeof(s_msg), "%s", "内存不足(转换缓冲)");
                                    s_prog.result = SUB_ERR_MEM_PSRAM;
                                    convOk = false;
                                }
                                else if (!rsfSimpleToCfg(imp, implen, conv, RSF_OUT_MAX, &rsf))
                                {
                                    snprintf(s_msg, sizeof(s_msg), "%s", "简易格式无有效电台");
                                    s_prog.result = SUB_ERR_PARSE;
                                    convOk = false;
                                }
                                else
                                {
                                    imp = conv;
                                    implen = strlen(conv);
                                    LOG_PRINTF("[radiosub] simple fmt: %d cats %d stns dropped=%d\n",
                                                  rsf.cats, rsf.stns, rsf.dropped);
                                }
                            }
                            if (convOk && !s_prog.cancel)
                            {
                                s_prog.stage = SUB_STAGE_APPLY;
                                RepCtx rc = {};
                                ConfigResult r = configTxtImport(imp, implen, CFG_TXT_NET, repCb, &rc);
                                if (!r.ok)
                                {
                                    snprintf(s_msg, sizeof(s_msg), "导入失败: %s", r.err);
                                    s_prog.result = SUB_ERR_PARSE;
                                }
                                else
                                {
                                    NetCatEntry e[CFG_CAT_MAX];
                                    int n = 0;
                                    ConfigVersion v = {};
                                    int st = 0;
                                    if (configGetNetIndex(e, &n, &v))
                                        for (int i = 0; i < n; i++) st += e[i].count;
                                    s_cats = n;
                                    s_stns = st;
                                    s_lastAt = (uint32_t)time(nullptr);
                                    s_lastOk = true;
                                    if (rsf.stns > 0 && rsf.dropped > 0)
                                        snprintf(s_msg, sizeof(s_msg), "%d类%d台(截断)", n, st);
                                    else
                                        snprintf(s_msg, sizeof(s_msg), "%d类%d台", n, st);
                                    netradio_catalog_reload();
                                    s_prog.result = SUB_OK;
                                    ok = true;
                                }
                            }
                            else if (s_prog.cancel)
                            {
                                snprintf(s_msg, sizeof(s_msg), "%s", "已取消");
                                s_prog.result = SUB_ERR_CANCEL;
                            }
                            if (conv)
                            {
                                heap_caps_free(conv); /* 必须在返回前释放（后续 PodSub 刷新还要跑） */
                                conv = NULL;
                            }
                            /* 存为本地副本（IA 重构 §4.2 D1）：原文落盘 + 导入成功后切 local。
                             * 2026-11-15 五项修复真机暴露：s_saveToLocal 原先只置位无消费点
                             * （txt/snap 恒无效）——此处补消费；导入失败不切模式（原文已落盘，
                             * 用户可手动切/重试），写入失败保留 URL 模式并如实报错。 */
                            if (s_saveToLocal)
                            {
                                File lf = LittleFS.open(RADIO_SUB_LOCAL_PATH, "w");
                                bool wok = false;
                                if (lf)
                                {
                                    wok = (lf.write((const uint8_t *)buf, sink.length()) == sink.length());
                                    lf.close();
                                }
                                if (!wok)
                                {
                                    snprintf(s_msg, sizeof(s_msg), "%s", "本地副本写入失败");
                                    s_prog.result = SUB_ERR_PARSE;
                                    ok = false;
                                }
                                else if (ok)
                                {
                                    radioSubSetMode(RADIO_SUB_MODE_LOCAL);
                                    snprintf(s_msg, sizeof(s_msg), "%s", "已存本地副本");
                                    LOG_PRINTF("[radiosub] saved local copy %uB -> %s\n",
                                                   (unsigned)sink.length(), RADIO_SUB_LOCAL_PATH);
                                }
                            }
                        }
                        heap_caps_free(buf); /* 256KB PSRAM 下载缓冲：结束即还 */
                    }
                }
            }
            else
            {
                /* 2.26.2：库内负码（-1 连接失败/-5 连接中断等）转用户可读；正码保留 HTTP 码 */
                if (code < 0)
                    snprintf(s_msg, sizeof(s_msg), "%s", "网络连接失败");
                else
                    snprintf(s_msg, sizeof(s_msg), "HTTP %d", code);
                s_prog.result = SUB_ERR_HTTP;
            }
            http.end();
        }
        else
        {
            snprintf(s_msg, sizeof(s_msg), "%s", "URL 无效");
            s_prog.result = SUB_ERR_NO_URL;
        }
    }
    if (!ok)
    {
        s_lastOk = false;
        if (s_msg[0] == 0)
        {
            snprintf(s_msg, sizeof(s_msg), "%s", "刷新失败");
            if (s_prog.result == SUB_OK) s_prog.result = SUB_ERR_HTTP;
        }
    }
    s_refreshing = false;
    s_pending = false;
    s_saveToLocal = false; /* 一次性请求：终态清位（WiFi/OTA 早退分支在函数前段，保留待重试） */
    saveState();
    LOG_PRINTF("[radiosub] refresh %s: %s (%d cats %d stns)\n", ok ? "OK" : "FAIL", s_msg, s_cats, s_stns);
    return ok;
}

bool radioSubInfo(char *msg, size_t cap, int *cats, int *stns, bool *lastOk, uint32_t *lastAt)
{
    if (msg && cap) snprintf(msg, cap, "%s", s_msg);
    if (cats) *cats = s_cats;
    if (stns) *stns = s_stns;
    if (lastOk) *lastOk = s_lastOk;
    if (lastAt) *lastAt = s_lastAt;
    return s_url[0] != 0;
}
#endif /* ARDUINO */
