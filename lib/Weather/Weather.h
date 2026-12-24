/**
 * @file Weather.h
 * @brief 日历天气任务层（docs/日历天气方案.md v1.2）：WiFi 会话 + NTP 对时 +
 *        HTTP 拉取 + 解析 + 快照/NVS 缓存。架构对齐 lib/NetRadio（命令队列 +
 *        状态快照，UI 绝不直接碰网络），本模块不含 LVGL（UI 在 lib/WeatherUI）。
 *
 * 生命周期（懒启动）：首次 page_enter 建任务并连 WiFi（owner 归属仲裁见
 * lib/WifiCreds）；page_leave 断 WiFi 回收内存，任务保留待重用。
 * 数据源可配（编译期，tools/MINI4732-config.txt → WeatherConfig.h 生成）：
 * v1 内置 itboy（中国天气网镜像，纯 HTTP）与 openmeteo 两种解析 profile。
 * 时间源：NTP（configTzTime CST-8）→ itboy 响应 date/updateTime 兜底 →
 * 皆无 = 未对时（timeValid=false，UI 显示占位态，绝不渲染 1970，方案 §3.4）。
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ===== 图标码（与 lib/WeatherUI/weather_icons.c 查表顺序一一对应，勿乱序） ===== */
enum WeatherIconCode
{
    WICON_CLEAR_DAY = 0,
    WICON_CLEAR_NIGHT,
    WICON_PARTLY_CLOUDY_DAY,
    WICON_PARTLY_CLOUDY_NIGHT,
    WICON_CLOUDY,
    WICON_RAIN,
    WICON_EXTREME_RAIN,
    WICON_THUNDERSTORMS,
    WICON_SNOW,
    WICON_EXTREME_SNOW,
    WICON_SLEET,
    WICON_FOG,
    WICON_MIST,
    WICON_HAZE,
    WICON_DUST,
    WICON_NOT_AVAILABLE,
    WICON_N
};

/* ===== 状态（UI 唯一数据源；weather_get_status 线程安全拷贝） ===== */
enum WeatherWifiState
{
    WW_OFF = 0,    /* 会话外/已关闭 */
    WW_CONNECTING, /* 连接中（多候选轮试） */
    WW_CONNECTED,  /* 已连接 */
    WW_FAILED      /* 连接失败（重试中/放弃） */
};
enum WeatherFetchState
{
    WF_IDLE = 0,   /* 未拉取（可能正显示 NVS 缓存） */
    WF_UPDATING,   /* 拉取中 */
    WF_OK,         /* 本次拉取成功 */
    WF_FAIL        /* 本次拉取失败（见 WeatherErr） */
};
enum WeatherErr
{
    WERR_NONE = 0,
    WERR_NET,     /* 网络层失败（连接/读超时/DNS） */
    WERR_HTTP,    /* HTTP 非 200 */
    WERR_NOTJSON, /* 响应非 JSON（HTML 门户劫持页/CDN 错误页） */
    WERR_FIELDS,  /* JSON 结构对但字段缺失/为空 */
    WERR_GZIP     /* Content-Encoding 非 identity（core 2.0.17 不解压，方案 §2.2） */
};

/* 单日预报（定长，任务层→UI 拷贝传递） */
#define WX_DAY_N 3
#define WX_TEXT_N 20
typedef struct WeatherDay
{
    int16_t dateY;  /* 年月日（2026-09-27） */
    uint8_t dateM;
    uint8_t dateD;
    uint8_t week;      /* 0=周日 .. 6=周六 */
    int16_t tMax;      /* 最高温 0.1℃（267 = 26.7℃） */
    int16_t tMin;      /* 最低温 0.1℃ */
    uint8_t icon;      /* WeatherIconCode */
    char text[WX_TEXT_N]; /* 中文类型（多云/小雨…，UTF-8） */
} WeatherDay;

typedef struct WeatherStatus
{
    uint8_t wifiState;   /* WeatherWifiState */
    uint8_t fetchState;  /* WeatherFetchState */
    uint8_t err;         /* WeatherErr */
    bool hasCache;       /* 快照有数据（本次会话或 NVS 缓存） */
    uint32_t dataEpoch;  /* 数据获取时刻（epoch 秒；0=未知） */
    uint16_t dataAgeMin; /* 距现在的分钟数（UI 显示"数据 HH:MM"） */
    /* 当前天气 */
    char city[24];       /* 城市名（UTF-8） */
    int16_t tempNow;     /* 实时温 0.1℃ */
    int16_t feelsLike;   /* 体感温 0.1℃（缺省 SHRT_MIN） */
    uint8_t humidity;    /* 相对湿度 %（缺省 255） */
    int16_t pm25;        /* PM2.5（缺省 -1） */
    char quality[16];    /* 空气质量（优/良…） */
    char windFx[12];     /* 风向（西北风） */
    uint8_t windFl;      /* 风力级（1~12，缺省 0） */
    uint8_t iconNow;     /* WeatherIconCode（当前） */
    char textNow[WX_TEXT_N];
    WeatherDay days[WX_DAY_N]; /* 今明后 3 日 */
    /* 时间（对时结果） */
    bool timeValid;      /* 方案 §3.4：epoch 在 2023-11~2100 视为有效 */
    bool timeFromItboy;  /* 时间来自 itboy date 兜底（非 NTP） */
} WeatherStatus;

/* ===== 生命周期与命令（对齐 netradio_* 模式） ===== */
void weather_init(void);
uint32_t weather_cmd_page_enter(void);      /* 返回页代际 gen */
void weather_cmd_page_leave(uint32_t gen);  /* 迟到的 leave 由任务侧按 gen 丢弃 */
void weather_cmd_refresh(void);             /* 手动/定时刷新（60s 节流在任务侧） */

/* ===== 延时关网（§17.15：退页保关联 WIFI_IDLE_KEEP_MS 再真关；docs/半圆波段轮盘方案.md） ===== */
bool weather_wifi_idle(void);            /* 空闲窗口态（页不活动且会话无需网；netSvc/门户转 own 前置查询） */
void weather_wifi_release_request(void); /* 请求立即释放空闲窗口（投队列；页活动时任务侧 no-op） */

/* 快照拷贝（互斥锁内整结构拷出） */
void weather_get_status(WeatherStatus *out);

/* 天气地区运行时配置（门户"天气"标签；docs/设备配置门户方案.md）
 * cityCode：itboy 城市码（6~12 位数字）；get 返回 false=NVS 未配置（用编译期默认）。
 * set 落盘 NVS("wx")/rcity，下次拉取即生效（无需重启）。 */
bool weather_get_region(char *cityCode, size_t cap);
bool weather_set_region(const char *cityCode);

/* 纯函数映射（WeatherParse 提供，此处声明供 UI 复用） */
uint8_t weather_icon_from_type(const char *cnType, bool isNight);

#ifdef __cplusplus
}
#endif
