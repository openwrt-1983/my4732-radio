/**
 * @file NetTimeSync.cpp
 * @brief 网络对时公共方法实现（§17.13e）——host 清单与 Weather 链同源
 */
#include "LogGate.h" /* 2.26.13 global log gate */

#include "NetTimeSync.h"
#include "NtpParse.h"
#include <Arduino.h>
#include <WiFi.h>
#include <time.h>
#include <sys/time.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <lwip/sockets.h>
#include <lwip/netdb.h>
#include <lwip/inet.h>
#include <esp_system.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <atomic>

static std::atomic<bool> s_taskRunning{false};

bool netimesync_valid(void)
{
    return time(nullptr) > 1000000000L;
}

/* 一次性 NTP 查询（2026-11-02）：绕开 lwIP SNTP 的随机启动延迟
 * （SNTP_STARTUP_DELAY_FUNC = LWIP_RAND() % CONFIG_LWIP_SNTP_MAXIMUM_STARTUP_DELAY，
 * 真机实测 cfg→ok 在 1.1~3.6s 随机）。非阻塞 socket + 20ms 短轮询（项目规范 §11.1：
 * 本构建 SO_RCVTIMEO/select 超时不可用）。host 仅接受 IPv4 字面量——开机首次 DNS
 * 实测 2~3.5s，快路径不碰域名；域名只留给 configTzTime 兜底。
 * 成功=settimeofday 已写入，返回 true。 */
static bool ntpQueryOnce(const char *host, uint32_t budgetMs)
{
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(123);
    if (inet_pton(AF_INET, host, &sa.sin_addr) != 1)
        return false; /* 只收 IP 字面量（域名解析是阻塞的，不在快路径用） */
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0)
        return false;
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0)
    {
        close(fd);
        return false; /* 非阻塞设置失败=recv 可能永久阻塞，直接放弃本轮 */
    }
    uint8_t pkt[48];
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 0x1B; /* LI=0 VN=3 Mode=3(client) */
    /* 请求的 transmit 时间戳写一个非零标记（move 后的 origin 回验用） */
    uint32_t mark = (uint32_t)millis() | 1u;
    pkt[40] = (uint8_t)(mark >> 24);
    pkt[41] = (uint8_t)(mark >> 16);
    pkt[42] = (uint8_t)(mark >> 8);
    pkt[43] = (uint8_t)mark;
    bool ok = false;
    if (sendto(fd, pkt, sizeof(pkt), 0, (struct sockaddr *)&sa, sizeof(sa)) >= 0)
    {
        uint32_t t0 = millis();
        while (millis() - t0 < budgetMs)
        {
            struct sockaddr_in from;
            socklen_t fromLen = sizeof(from);
            uint8_t rx[48];
            int n = recvfrom(fd, rx, sizeof(rx), MSG_DONTWAIT,
                             (struct sockaddr *)&from, &fromLen);
            if (n >= 48)
            {
                uint32_t epoch = 0;
                /* 源地址必须是查询目标 + origin 必须回显本请求标记（防同网段伪造） */
                if (from.sin_addr.s_addr == sa.sin_addr.s_addr &&
                    ntpOriginMatches(rx, (uint32_t)n, pkt, sizeof(pkt)) &&
                    ntpParseServerTime(rx, (uint32_t)n, &epoch))
                {
                    struct timeval tv;
                    tv.tv_sec = (time_t)epoch;
                    tv.tv_usec = 0;
                    ok = (settimeofday(&tv, nullptr) == 0);
                    if (ok)
                        break;
                }
            }
            else if (n < 0 && errno != EWOULDBLOCK && errno != EAGAIN)
            {
                break; /* 真错误（含对端 ICMP 拒绝）：本轮放弃 */
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
    close(fd);
    return ok;
}

static void timesyncTask(void *)
{
    uint32_t t0 = millis();
    LOG_PRINTLN("[timesync] task start");
    WiFi.setSleep(false); /* 刚连上可能还在 DTIM 省电节奏：显式 WIFI_PS_NONE */
    /* 快路径：固定 IP 直连（阿里云 NTP，实测 RTT 18ms），两台 IP 兜底；总预算 4s。
     * 域名不参与快路径——开机首次 DNS 实测 2~3.5s。 */
    bool fast = ntpQueryOnce("203.107.6.88", 2500) || ntpQueryOnce("120.25.115.20", 1500);
    /* 官方客户端照常配一次：①快路径失败时由它兜底（带随机启动延迟+15s 轮询）；
     * ②成功后由它负责周期重校（CONFIG_LWIP_SNTP_UPDATE_DELAY=3h）。 */
    configTzTime("CST-8", "203.107.6.88", "ntp.aliyun.com", "cn.pool.ntp.org");
    if (!fast)
    {
        while (millis() - t0 < 15000)
        {
            if (netimesync_valid())
                break;
            vTaskDelay(pdMS_TO_TICKS(500));
        }
    }
    if (netimesync_valid())
        LOG_PRINTF("[timesync] ok%s epoch=%lu +%ums\n", fast ? "(fast)" : "(sntp)",
                      (unsigned long)time(nullptr), (unsigned)(millis() - t0));
    else
        LOG_PRINTF("[timesync] give up +%ums\n", (unsigned)(millis() - t0));
    s_taskRunning.store(false);
    vTaskDelete(NULL); /* 一次性任务自删（RAM 归还） */
}

/* WiFi 事件：拿到 IP 即点火（DHCP 未完时 localIP 为 0，kick 内部会拒） */
static void netimesyncEvt(WiFiEvent_t ev, WiFiEventInfo_t)
{
    if (ev == ARDUINO_EVENT_WIFI_STA_GOT_IP)
    {
#ifdef WIFI_TEST_HOOKS
        LOG_PRINTF("[timesync] got_ip ip=%s epoch=%lu valid=%d\n",
                      WiFi.localIP().toString().c_str(), (unsigned long)time(nullptr),
                      (int)netimesync_valid());
#endif
        netimesync_kick();
    }
}

void netimesync_init(void)
{
    s_taskRunning.store(false); /* 启动代码已清 .bss——此行属冗余保险（互审 P2-4：措辞修正） */
    /* 2026-11-02（用户验收：对时提前到 3~5s）：任一路径把 STA 连上（推送 castWifiEnsure /
     * 网收页 / 天气页 / netSvc）都会走 GOT_IP——在此点火对时，不再干等 netSvc 的 boot+22s
     * 首轮。回调只做「建一次性 8K 任务」，不阻塞事件任务；已准/在跑时 kick 内部幂等。 */
    WiFi.onEvent(netimesyncEvt);
}

void netimesync_kick(void)
{
    /* §17.14 语义注记：configTzTime 启动的 SNTP 常驻 lwip tcpip 线程（断网退避重试、
     * 重连自愈，无需重配）——kick 只负责本 boot 首次点火；失败 re-kick 由调用方
     * 连接沿覆盖（幂等门防重）。门=连接+IP 就绪（DHCP 未完 kick 会空烧 15s 窗）。 */
    if (netimesync_valid())
        return; /* 已准：幂等空操作 */
    if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < 25000)
    {
#ifdef WIFI_TEST_HOOKS
        LOG_PRINTF("[timesync] kick skip: low mem %u\n",
                      (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
#endif
        return;
    }
    if (WiFi.status() != WL_CONNECTED || WiFi.localIP() == IPAddress(0, 0, 0, 0))
    {
#ifdef WIFI_TEST_HOOKS
        LOG_PRINTF("[timesync] kick skip: wifi st=%d ip=%s\n",
                      (int)WiFi.status(), WiFi.localIP().toString().c_str());
#endif
        return;
    }
    /* 原子 CAS 占坑（2026-11-02 互审 P2）：事件任务与 netRadioTask 可能并发 kick，
     * 非原子 bool 会双建 8K 任务 */
    bool expected = false;
    if (!s_taskRunning.compare_exchange_strong(expected, true))
        return; /* 在跑 */
    /* 8K 栈=Weather 任务安全画像（configTzTime+SNTP 初始化链实测需求）；
     * 优先级 1（低于 UI/音频）、核 0（与网络栈同核） */
    if (xTaskCreatePinnedToCore(timesyncTask, "timesync", 8192, NULL, 1, NULL, 0) != pdPASS)
    {
        s_taskRunning.store(false); /* 建任务失败：放下轮再试 */
        LOG_PRINTLN("[timesync] task create FAIL"); /* §17.14 P2-3：现场留痕（四门测不到） */
    }
}
