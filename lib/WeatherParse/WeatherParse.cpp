/**
 * @file WeatherParse.cpp
 * @brief 天气 JSON 解析实现（ArduinoJson 7；说明见 WeatherParse.h）
 */
#include "WeatherParse.h"
#include <string.h>
#include <stdlib.h>
#include <ArduinoJson.h>

/* ===== 小工具 ===== */

static void scpy(char *dst, size_t cap, const char *src)
{
    if (!src)
        return;
    size_t n = strlen(src);
    if (n >= cap)
    {
        n = cap - 1;
        /* UTF-8 码位边界回退（互审 P2-8）：src[n] 为续字节(10xxxxxx)说明切在码位中间 */
        while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80)
            n--;
    }
    memcpy(dst, src, n);
    dst[n] = 0;
}

/* "高温 28℃"/"低温 -3℃" → 0.1℃ 整数：取首个（可负）数字串 ×10 四舍五入 */
static int16_t temp_from_cn(const char *s)
{
    if (!s)
        return -32768;
    while (*s && (*s == ' ' || *s < '0' || *s > '9'))
    {
        if (*s == '-')
            break;
        s++;
    }
    if (*s != '-' && (*s < '0' || *s > '9'))
        return -32768;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    /* 有小数（.5 等）时四舍五入到 0.1℃ 档没必要——源数据本身是整数 */
    return (int16_t)(v * 10);
}

static int16_t temp_x10_from_num(float v) { return (int16_t)(v * 10.0f + (v >= 0 ? 0.5f : -0.5f)); }

/* 廉价预检：首个非空白字符必须是 '{'（Filter 模式会静默跳过无法识别的内容，
 * HTML 门户页/CDN 错误页不报错，必须显式拦截 → WPARSE_BAD_JSON，互审 P1-9） */
static bool json_looks_object(const char *json, size_t len)
{
    size_t i = 0;
    while (i < len && (json[i] == ' ' || json[i] == '\t' || json[i] == '\r' || json[i] == '\n'))
        i++;
    return i < len && json[i] == '{';
}

/* days from civil（Hinnant；对时兜底 epoch 计算用，与 LunarCal 同式） */
static long days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153u * (m + (m > 2 ? -3 : 9)) + 2u) / 5u + d - 1u;
    unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097L + (long)doe - 719468L;
}

bool weather_parse_ymd(const char *ymd, int16_t *y, uint8_t *m, uint8_t *d)
{
    if (!ymd || strlen(ymd) < 10 || ymd[4] != '-' || ymd[7] != '-')
        return false;
    *y = (int16_t)atoi(ymd);
    *m = (uint8_t)atoi(ymd + 5);
    *d = (uint8_t)atoi(ymd + 8);
    return *y >= 1900 && *y <= 2100 && *m >= 1 && *m <= 12 && *d >= 1 && *d <= 31;
}

uint8_t weather_day_of_week(int16_t y, uint8_t m, uint8_t d)
{
    /* Sakamoto 算法（1970+ 与 1900+ 均成立，闰表覆盖 1900-2100） */
    static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m < 3)
        y -= 1;
    int w = (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7; /* 0=周日 */
    return (uint8_t)(w < 0 ? w + 7 : w);
}

/* "星期日/星期一…" → 0..6 */
static uint8_t week_from_cn(const char *s)
{
    if (!s || strlen(s) < 6)
        return 7;
    const char *p = strstr(s, "星期");
    if (!p)
        return 7;
    p += 6; /* "星期" UTF-8 为 6 字节 */
    static const char *names[7] = {"日", "一", "二", "三", "四", "五", "六"};
    for (uint8_t i = 0; i < 7; i++)
        if (strncmp(p, names[i], 3) == 0)
            return i;
    return 7;
}

/* ===== itboy 解析 ===== */

int weather_parse_itboy(const char *json, size_t len, WeatherStatus *out)
{
    if (!json || !out || len == 0 || len > 65536)
        return WPARSE_ERR;
    if (!json_looks_object(json, len))
        return WPARSE_BAD_JSON;

    JsonDocument filter;
    filter["status"] = true;
    filter["date"] = true;
    filter["cityInfo"]["city"] = true;
    filter["cityInfo"]["updateTime"] = true;
    for (int i = 0; i < WX_DAY_N; i++) /* 前 3 日（数组过滤按槽位逐个声明） */
    {
        JsonObject fd = filter["data"]["forecast"][i].to<JsonObject>();
        fd["ymd"] = true;
        fd["week"] = true;
        fd["high"] = true;
        fd["low"] = true;
        fd["fx"] = true;
        fd["fl"] = true;
        fd["type"] = true;
    }
    filter["data"]["shidu"] = true;
    filter["data"]["pm25"] = true;
    filter["data"]["quality"] = true;
    filter["data"]["wendu"] = true;

    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, json, len, DeserializationOption::Filter(filter));
    if (err)
        return WPARSE_BAD_JSON;

    if (doc["status"].isNull() || doc["status"].as<int>() != 200)
        return WPARSE_NO_FIELDS;
    const char *city = doc["cityInfo"]["city"];
    JsonArray fc = doc["data"]["forecast"];
    if (!city || fc.isNull() || fc.size() < 1)
        return WPARSE_NO_FIELDS;

    memset(out, 0, sizeof(*out));
    out->feelsLike = -32768;
    out->humidity = 255;
    out->pm25 = -1;
    out->timeFromItboy = true;

    scpy(out->city, sizeof(out->city), city);
    out->tempNow = temp_x10_from_num(doc["data"]["wendu"].as<float>());
    const char *shidu = doc["data"]["shidu"];
    if (shidu)
        out->humidity = (uint8_t)atoi(shidu);
    out->pm25 = (int16_t)(doc["data"]["pm25"].as<float>() + 0.5f);
    scpy(out->quality, sizeof(out->quality), doc["data"]["quality"] | "");

    /* 前 0 日=今天：当前天气；0..2 填 days[]（不足 3 日的后续格置零） */
    uint8_t n = fc.size() > WX_DAY_N ? WX_DAY_N : (uint8_t)fc.size();
    for (uint8_t i = 0; i < WX_DAY_N; i++)
    {
        WeatherDay *dd = &out->days[i];
        if (i >= n)
        {
            dd->dateY = 0;
            continue;
        }
        JsonObject o = fc[i];
        int16_t y;
        uint8_t m, d;
        if (weather_parse_ymd(o["ymd"] | "", &y, &m, &d))
        {
            dd->dateY = y;
            dd->dateM = m;
            dd->dateD = d;
            dd->week = week_from_cn(o["week"] | "");
            if (dd->week > 6)
                dd->week = weather_day_of_week(y, m, d);
        }
        else
            dd->dateY = 0;
        dd->tMax = temp_from_cn(o["high"] | "");
        dd->tMin = temp_from_cn(o["low"] | "");
        scpy(dd->text, WX_TEXT_N, o["type"] | "");
        if (i == 0)
        {
            const char *fx = o["fx"];
            if (fx)
                scpy(out->windFx, sizeof(out->windFx), fx);
            const char *fl = o["fl"];
            if (fl)
                out->windFl = (uint8_t)atoi(fl);
            scpy(out->textNow, WX_TEXT_N, o["type"] | "");
            out->iconNow = weather_icon_from_type(out->textNow, false); /* 日夜在任务层按时刻重选 */
        }
        dd->icon = weather_icon_from_type(dd->text, false);
    }

    /* 对时兜底：date "20260927" + updateTime "14:14" → dataEpoch（本地时刻，CST-8 语境） */
    const char *dt = doc["date"];
    const char *ut = doc["cityInfo"]["updateTime"];
    if (dt && strlen(dt) >= 8 && ut && strlen(ut) >= 5)
    {
        struct YMD
        {
            int16_t y;
            uint8_t m, d;
        } ymd = {(int16_t)((dt[0] - '0') * 1000 + (dt[1] - '0') * 100 + (dt[2] - '0') * 10 + (dt[3] - '0')),
                 (uint8_t)((dt[4] - '0') * 10 + (dt[5] - '0')),
                 (uint8_t)((dt[6] - '0') * 10 + (dt[7] - '0'))};
        int hh = (ut[0] - '0') * 10 + (ut[1] - '0');
        int mm = (ut[3] - '0') * 10 + (ut[4] - '0');
        if (ymd.y > 2020 && hh >= 0 && hh < 24 && mm >= 0 && mm < 60)
        {
            long days = days_from_civil(ymd.y, ymd.m, ymd.d); /* 1970 基准 */
            out->dataEpoch = (uint32_t)(days * 86400L + hh * 3600L + mm * 60L - 8 * 3600L); /* CST-8 → UTC */
        }
    }
    if (out->dataEpoch == 0)
        out->dataEpoch = 0; /* 未知保持 0 */
    return WPARSE_OK;
}

/* ===== Open-Meteo 解析 ===== */

uint8_t weather_icon_from_wmo(int code, bool isNight, const char **text)
{
    uint8_t ic;
    const char *t;
    if (code == 0)
    {
        ic = isNight ? WICON_CLEAR_NIGHT : WICON_CLEAR_DAY;
        t = "晴";
    }
    else if (code == 1 || code == 2)
    {
        ic = isNight ? WICON_PARTLY_CLOUDY_NIGHT : WICON_PARTLY_CLOUDY_DAY;
        t = "多云";
    }
    else if (code == 3)
    {
        ic = WICON_CLOUDY;
        t = "阴";
    }
    else if (code == 45 || code == 48)
    {
        ic = WICON_FOG;
        t = "雾";
    }
    else if (code >= 51 && code <= 57)
    {
        ic = WICON_RAIN;
        t = "毛毛雨";
    }
    else if (code == 66 || code == 67)
    {
        ic = WICON_SLEET;
        t = "冻雨";
    }
    else if ((code >= 61 && code <= 65) || (code >= 80 && code <= 82))
    {
        ic = (code == 63 || code == 65 || code == 82) ? WICON_EXTREME_RAIN : WICON_RAIN;
        t = "雨";
    }
    else if ((code >= 71 && code <= 77) || code == 85 || code == 86)
    {
        ic = (code == 75 || code == 77 || code == 86) ? WICON_EXTREME_SNOW : WICON_SNOW;
        t = "雪";
    }
    else if (code >= 95)
    {
        ic = WICON_THUNDERSTORMS;
        t = "雷阵雨";
    }
    else
    {
        ic = WICON_NOT_AVAILABLE;
        t = "未知";
    }
    if (text)
        *text = t;
    return ic;
}

int weather_parse_openmeteo(const char *json, size_t len, WeatherStatus *out)
{
    if (!json || !out || len == 0 || len > 65536)
        return WPARSE_ERR;
    if (!json_looks_object(json, len))
        return WPARSE_BAD_JSON;

    JsonDocument filter;
    filter["current"]["temperature_2m"] = true;
    filter["current"]["relative_humidity_2m"] = true;
    filter["current"]["apparent_temperature"] = true;
    filter["current"]["weather_code"] = true;
    JsonObject dd = filter["daily"].to<JsonObject>();
    dd["time"] = true;
    dd["weather_code"] = true;
    dd["temperature_2m_max"] = true;
    dd["temperature_2m_min"] = true;

    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, json, len, DeserializationOption::Filter(filter));
    if (err)
        return WPARSE_BAD_JSON;

    JsonArray times = doc["daily"]["time"];
    JsonArray wcodes = doc["daily"]["weather_code"];
    JsonArray tmax = doc["daily"]["temperature_2m_max"];
    JsonArray tmin = doc["daily"]["temperature_2m_min"];
    if (doc["current"]["temperature_2m"].isNull() || times.isNull() || wcodes.isNull() ||
        tmax.isNull() || tmin.isNull() || times.size() < 1)
        return WPARSE_NO_FIELDS;

    memset(out, 0, sizeof(*out));
    out->tempNow = temp_x10_from_num(doc["current"]["temperature_2m"].as<float>());
    out->feelsLike = temp_x10_from_num(doc["current"]["apparent_temperature"].as<float>());
    if (doc["current"]["relative_humidity_2m"].isNull())
        out->humidity = 255;
    else
        out->humidity = doc["current"]["relative_humidity_2m"].as<uint8_t>();
    out->pm25 = -1;
    out->timeFromItboy = false;
    scpy(out->city, sizeof(out->city), ""); /* Open-Meteo 按坐标查询无城市名 */

    int wc = doc["current"]["weather_code"].as<int>();
    out->iconNow = weather_icon_from_wmo(wc, false, NULL);
    const char *txt = NULL;
    weather_icon_from_wmo(wc, false, &txt);
    scpy(out->textNow, WX_TEXT_N, txt);

    uint8_t n = times.size() > WX_DAY_N ? WX_DAY_N : (uint8_t)times.size();
    for (uint8_t i = 0; i < WX_DAY_N; i++)
    {
        WeatherDay *dp = &out->days[i];
        if (i >= n)
        {
            dp->dateY = 0;
            continue;
        }
        int16_t y;
        uint8_t m, d;
        if (weather_parse_ymd(times[i] | "", &y, &m, &d))
        {
            dp->dateY = y;
            dp->dateM = m;
            dp->dateD = d;
            dp->week = weather_day_of_week(y, m, d);
        }
        else
            dp->dateY = 0;
        dp->tMax = temp_x10_from_num(tmax[i].as<float>());
        dp->tMin = temp_x10_from_num(tmin[i].as<float>());
        int c = wcodes[i].as<int>();
        const char *t2 = NULL;
        dp->icon = weather_icon_from_wmo(c, false, &t2);
        scpy(dp->text, WX_TEXT_N, t2);
    }
    return WPARSE_OK;
}

/* ===== 中文类型 → 图标（itboy/中国天气网全集，前长后短按序匹配） ===== */

uint8_t weather_icon_from_type(const char *cnType, bool isNight)
{
    if (!cnType || !*cnType)
        return WICON_NOT_AVAILABLE;
    /* 含匹配表：顺序即优先级（"雷阵雨伴有冰雹"先于"雷阵雨"先于"阵雨"…） */
    static const struct
    {
        const char *key;
        uint8_t dayIcon;
        uint8_t nightIcon; /* SAME=与 day 相同 */
    } T[] = {
        {"雷", WICON_THUNDERSTORMS, WICON_THUNDERSTORMS},
        {"冰雹", WICON_THUNDERSTORMS, WICON_THUNDERSTORMS},
        {"雨夹雪", WICON_SLEET, WICON_SLEET},
        {"冻雨", WICON_SLEET, WICON_SLEET},
        {"暴雪", WICON_EXTREME_SNOW, WICON_EXTREME_SNOW},
        {"大雪", WICON_EXTREME_SNOW, WICON_EXTREME_SNOW},
        {"雪", WICON_SNOW, WICON_SNOW},
        {"暴雨", WICON_EXTREME_RAIN, WICON_EXTREME_RAIN},
        {"大雨", WICON_RAIN, WICON_RAIN},
        {"阵雨", WICON_RAIN, WICON_RAIN},
        {"小雨", WICON_RAIN, WICON_RAIN},
        {"中雨", WICON_RAIN, WICON_RAIN},
        {"雨", WICON_RAIN, WICON_RAIN},
        {"沙尘暴", WICON_DUST, WICON_DUST},
        {"浮尘", WICON_DUST, WICON_DUST},
        {"扬沙", WICON_DUST, WICON_DUST},
        {"尘", WICON_DUST, WICON_DUST},
        {"霾", WICON_HAZE, WICON_HAZE},
        {"雾", WICON_FOG, WICON_FOG},
        {"阴", WICON_CLOUDY, WICON_CLOUDY},
        {"多云", WICON_PARTLY_CLOUDY_DAY, WICON_PARTLY_CLOUDY_NIGHT},
        {"晴", WICON_CLEAR_DAY, WICON_CLEAR_NIGHT},
    };
    for (auto &e : T)
        if (strstr(cnType, e.key))
            return isNight ? e.nightIcon : e.dayIcon;
    return WICON_NOT_AVAILABLE;
}
