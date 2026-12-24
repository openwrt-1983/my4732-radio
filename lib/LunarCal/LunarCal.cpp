/**
 * @file LunarCal.cpp
 * @brief 农历换算/节气/节日 实现（经典 LUNAR_INFO 位编码算法；说明见 LunarCal.h）
 */
#include "LunarCal.h"
#include "LunarTable.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

/* ===== 基础 ===== */

long lunar_days_from_civil(int y, uint8_t m, uint8_t d)
{
    /* Howard Hinnant civil_from_days 逆运算的 days_from_civil */
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);                    /* [0,399] */
    unsigned doy = (153u * (m + (m > 2 ? -3 : 9)) + 2u) / 5u + d - 1u; /* [0,365] */
    unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;     /* [0,146096] */
    return era * 146097L + (long)doe - 719468L;
}

uint8_t solar_month_days(int y, uint8_t m)
{
    static const uint8_t MD[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m < 1 || m > 12)
        return 30;
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0))
        return 29;
    return MD[m - 1];
}

uint8_t lunar_weekday(int y, uint8_t m, uint8_t d)
{
    long days = lunar_days_from_civil(y, m, d);
    int w = (int)((days % 7) + 11) % 7; /* 1970-01-01 是周四：偏移 +4 → +11 使周日=0 */
    return (uint8_t)w;
}

/* ===== 农历年/月天数（LUNAR_INFO 位编码） ===== */

static uint8_t lunar_leap_month(int ly)
{
    uint8_t lm = (uint8_t)(LUNAR_INFO[ly - LUNAR_YEAR_MIN] & 0xF);
    return lm > 12 ? 0 : lm; /* 0xF 等非法值视为无闰（防御） */
}

static uint8_t lunar_leap_days(int ly)
{
    uint8_t lm = lunar_leap_month(ly);
    if (lm == 0)
        return 0;
    return (LUNAR_INFO[ly - LUNAR_YEAR_MIN] & 0x10000) ? 30 : 29;
}

static uint16_t lunar_year_days(int ly)
{
    uint16_t sum = 348;
    for (uint32_t i = 0x8000; i > 0x8; i >>= 1)
        sum += (uint16_t)((LUNAR_INFO[ly - LUNAR_YEAR_MIN] & i) ? 1 : 0);
    return (uint16_t)(sum + lunar_leap_days(ly));
}

/* 平月天数：1..12 */
static uint8_t lunar_month_days(int ly, uint8_t lm)
{
    return (LUNAR_INFO[ly - LUNAR_YEAR_MIN] & (0x10000u >> lm)) ? 30 : 29;
}

/* ===== 公历 → 农历（基准 1900-01-31 = 光绪二十六年正月初一） ===== */

bool lunar_from_solar(int y, uint8_t m, uint8_t d, struct LunarDate *out)
{
    if (!out || y < LUNAR_YEAR_MIN || y > LUNAR_YEAR_MAX || m < 1 || m > 12 || d < 1 || d > 31)
        return false;
    if (y == LUNAR_YEAR_MIN && (m < 1 || (m == 1 && d < 31)))
        return false; /* 有效域始于 1900-01-31 */

    long offset = lunar_days_from_civil(y, m, d) - lunar_days_from_civil(LUNAR_YEAR_MIN, 1, 31);
    if (offset < 0)
        return false;

    int ly = LUNAR_YEAR_MIN;
    while (offset >= lunar_year_days(ly))
    {
        offset -= lunar_year_days(ly);
        ly++;
        if (ly > LUNAR_YEAR_MAX)
            return false; /* 防御：超出表覆盖 */
    }

    uint8_t leap = lunar_leap_month(ly);
    /* 按规范顺序消费月份：平1..平leap → 闰leap → 平(leap+1)..平12。
     * 闰月槽报 (month=leap, leap=1)，与经典实现语义一致（勿把闰六月记成七月） */
    uint8_t idx = 1;
    bool leapDone = false;
    while (true)
    {
        bool useLeap = (leap != 0 && !leapDone && idx == leap + 1);
        uint16_t dm = useLeap ? lunar_leap_days(ly) : lunar_month_days(ly, idx);
        if (offset < dm)
        {
            out->year = (int16_t)ly;
            out->month = useLeap ? leap : idx;
            out->day = (uint8_t)(offset + 1);
            out->leap = useLeap ? 1 : 0;
            return true;
        }
        offset -= dm;
        if (useLeap)
            leapDone = true;
        else if (++idx > 12)
            return false; /* 防御：编码异常 */
    }
}

/* ===== 文本 ===== */

void lunar_date_text(const struct LunarDate *ld, char *out, size_t cap)
{
    if (!ld || !out || cap == 0)
        return;
    static const char *MN[12] = {"正", "二", "三", "四", "五", "六", "七", "八", "九", "十", "冬", "腊"};
    if (ld->month < 1 || ld->month > 12)
    {
        snprintf(out, cap, "--");
        return;
    }
    if (ld->day == 1)
    {
        snprintf(out, cap, "%s%s月", ld->leap ? "闰" : "", MN[ld->month - 1]);
        return;
    }
    const char *dn;
    if (ld->day == 20)
        dn = "二十";
    else if (ld->day == 30)
        dn = "三十";
    else if (ld->day < 11)
    {
        static const char *S[10] = {"初一", "初二", "初三", "初四", "初五", "初六", "初七", "初八", "初九", "初十"};
        dn = S[ld->day - 1];
    }
    else if (ld->day < 20)
    {
        static const char *T[9] = {"十一", "十二", "十三", "十四", "十五", "十六", "十七", "十八", "十九"};
        dn = T[ld->day - 11];
    }
    else
    {
        static const char *U[9] = {"廿一", "廿二", "廿三", "廿四", "廿五", "廿六", "廿七", "廿八", "廿九"};
        dn = U[ld->day - 21];
    }
    snprintf(out, cap, "%s%s月%s", ld->leap ? "闰" : "", MN[ld->month - 1], dn);
}

/* ===== 节气（LTERM_HEX 解码：组 k 覆盖公历月 2k+1/2k+2；日序见生成器头注释） ===== */

static const char *const TERM_NAMES[24] = {
    "小寒", "大寒", "立春", "雨水", "惊蛰", "春分", "清明", "谷雨", "立夏", "小满", "芒种", "夏至",
    "小暑", "大暑", "立秋", "处暑", "白露", "秋分", "寒露", "霜降", "立冬", "小雪", "大雪", "冬至"};

/* 取某年第 n 个节气（n=0..23）的日；月 = n/2+1。仅小写 hex 字符串 */
static uint8_t term_day(int y, uint8_t n)
{
    if (y < LUNAR_YEAR_MIN || y > LUNAR_YEAR_MAX)
        return 0;
    const char *ent = LTERM_HEX[y - LUNAR_YEAR_MIN];
    /* 槽序：组内 4 槽（1 位日、2 位日、1 位日、2 位日）→ 全年 24 槽 */
    uint8_t slot = n;                    /* 每组 4 槽，每槽对应一个节气 */
    uint8_t group = slot / 4, pos = slot % 4;
    char hex[6];
    memcpy(hex, ent + group * 5, 5);
    hex[5] = 0;
    long num = strtol(hex, NULL, 16);
    char dec[8];
    snprintf(dec, sizeof(dec), "%ld", num);
    size_t dl = strlen(dec);
    if (dl != 6)
        return 0; /* 编码约定 6 位十进制；异常防御 */
    switch (pos)
    {
    case 0:
        return (uint8_t)(dec[0] - '0');
    case 1:
        return (uint8_t)((dec[1] - '0') * 10 + (dec[2] - '0'));
    case 2:
        return (uint8_t)(dec[3] - '0');
    default:
        return (uint8_t)((dec[4] - '0') * 10 + (dec[5] - '0'));
    }
}

const char *lunar_term_name(int y, uint8_t m, uint8_t d)
{
    if (y < LUNAR_YEAR_MIN || y > LUNAR_YEAR_MAX || m < 1 || m > 12)
        return NULL;
    for (uint8_t n = 0; n < 24; n++)
    {
        if (n / 2 + 1 != m)
            continue;
        if (term_day(y, n) == d)
            return TERM_NAMES[n];
    }
    return NULL;
}

/* ===== 节日 ===== */

const char *lunar_festival(int y, uint8_t m, uint8_t d)
{
    /* 公历固定节日 */
    if (m == 1 && d == 1)
        return "元旦";
    if (m == 5 && d == 1)
        return "劳动节";
    if (m == 10 && d == 1)
        return "国庆节";

    struct LunarDate ld;
    if (!lunar_from_solar(y, m, d, &ld))
        return NULL;
    if (ld.leap)
        return NULL; /* 闰月不逢节 */

    if (ld.month == 1 && ld.day == 1)
        return "春节";
    if (ld.month == 1 && ld.day == 15)
        return "元宵节";
    if (ld.month == 5 && ld.day == 5)
        return "端午节";
    if (ld.month == 7 && ld.day == 7)
        return "七夕";
    if (ld.month == 8 && ld.day == 15)
        return "中秋节";
    if (ld.month == 9 && ld.day == 9)
        return "重阳节";
    if (ld.month == 12 && ld.day == 8)
        return "腊八节";

    /* 除夕：次日为下一个农历年的正月初一 */
    long days = lunar_days_from_civil(y, m, d) + 1;
    long a = days + 719468L; /* civil 逆运算（Hinnant civil_from_days） */
    long era = (a >= 0 ? a : a - 146096) / 146097;
    unsigned doe = (unsigned)(a - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long yy = (long)yoe + era * 400;
    unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    unsigned mp = (5u * doy + 2u) / 153u;
    unsigned dd = doy - (153u * mp + 2u) / 5u + 1u;
    unsigned mm = mp + (mp < 10 ? 3 : -9);
    yy += (mm <= 2);
    struct LunarDate nx;
    if (lunar_from_solar((int)yy, (uint8_t)mm, (uint8_t)dd, &nx) &&
        !nx.leap && nx.year == ld.year + 1 && nx.month == 1 && nx.day == 1)
        return "除夕";
    return NULL;
}
