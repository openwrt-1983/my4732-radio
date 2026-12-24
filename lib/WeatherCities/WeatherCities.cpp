/**
 * @file WeatherCities.cpp
 * @brief 天气城市码表查询实现（docs/设备配置门户方案.md 附录 K）。
 * 码表 54KB PROGMEM 直读（不拷 RAM）；label 由三级名拼接并按既定规则去重段：
 * 相邻两级同名，或下级名包含上级名时，label 去掉重复段。
 * 搜索排序：精确名优先（任一级名与任一段完全相等）→ 省序 → 记录序；同码去重（本表码唯一）。
 */
#include "WeatherCities.h"
#include "wxcity_table.h"
#include <string.h>

#define WXCITY_LABEL_CAP 72
#define WXCITY_NAME_CAP 48

/* ESP32 pgmspace 提供 word/dword 变体；逐字节组合实现平台无关（native 同路径） */
static inline uint16_t rdU16(const void *a)
{
    return (uint16_t)pgm_read_byte(a) | ((uint16_t)pgm_read_byte((const unsigned char *)a + 1) << 8);
}
static inline uint32_t rdU32(const void *a)
{
    return (uint32_t)pgm_read_byte(a) | ((uint32_t)pgm_read_byte((const unsigned char *)a + 1) << 8) |
           ((uint32_t)pgm_read_byte((const unsigned char *)a + 2) << 16) |
           ((uint32_t)pgm_read_byte((const unsigned char *)a + 3) << 24);
}

static char rdBlob(uint16_t off, uint8_t len, char *dst, size_t cap)
{
    if (len >= cap)
        len = (uint8_t)(cap - 1);
    for (uint8_t i = 0; i < len; i++)
        dst[i] = (char)pgm_read_byte(&WXCITY_NAMES_BLOB[off + i]);
    dst[len] = 0;
    return (char)len;
}

/* 分隔符长度：半角空格 / \t → 1；全角 U+3000（E3 80 80）→ 3；否则 0 */
static size_t sepLenAt(const char *b, size_t i, size_t n)
{
    if (i >= n)
        return 0;
    if (b[i] == ' ' || b[i] == '\t')
        return 1;
    if ((unsigned char)b[i] == 0xE3 && i + 2 < n &&
        (unsigned char)b[i + 1] == 0x80 && (unsigned char)b[i + 2] == 0x80)
        return 3;
    return 0;
}

int wxcity_split_query(const char *q, char *buf, size_t bufCap, const char *segs[], int maxSegs)
{
    /* q 为只读源，buf 为纯输出区（无别名自拷贝） */
    if (!q || !buf || bufCap == 0)
        return 0;
    size_t n = strlen(q);
    int nSegs = 0;
    size_t r = 0, w = 0;
    while (r <= n)
    {
        size_t sl = sepLenAt(q, r, n);
        if (sl)
        {
            r += sl;
            continue;
        }
        if (r >= n)
            break;
        size_t start = r;
        while (r < n && sepLenAt(q, r, n) == 0)
            r++;
        while (start < r && q[start] == ' ')
            start++; /* 段首残余空格（\t 已作分隔符） */
        if (r <= start)
            continue;
        bool hasNonAscii = false;
        for (size_t k = start; k < r; k++)
        {
            if ((unsigned char)q[k] >= 0x80)
            {
                hasNonAscii = true;
                break;
            }
        }
        if (!hasNonAscii)
            continue; /* 纯 ASCII 段无效（码表为中文，显式行为） */
        size_t len = r - start;
        if (nSegs < maxSegs && w + len + 1 < bufCap)
        {
            memcpy(buf + w, q + start, len);
            buf[w + len] = 0;
            segs[nSegs++] = buf + w;
            w += len + 1;
        }
    }
    return nSegs;
}

/* label 拼接 + 归一（规则与生成器 norm_label 一致）：逐段加入，
 * 与上一段相同 / 互为包含 → 跳过该段。 */
static void buildLabel(const char *prov, const char *city, const char *cnty,
                       char *out, size_t cap)
{
    const char *segs[3] = {prov, city, cnty};
    size_t o = 0;
    const char *last = NULL;
    size_t lastLen = 0;
    out[0] = 0;
    for (int i = 0; i < 3; i++)
    {
        const char *s = segs[i];
        size_t sl = strlen(s);
        if (sl == 0)
            continue;
        if (last && sl == lastLen && memcmp(s, last, sl) == 0)
            continue; /* 相邻同名 */
        if (last && (strstr(s, last) || strstr(last, s)))
            continue; /* 互为包含 */
        if (o && o + 1 < cap)
            out[o++] = ' ';
        if (o + sl >= cap)
            sl = cap - o - 1;
        memcpy(out + o, s, sl);
        o += sl;
        out[o] = 0;
        last = s;
        lastLen = sl;
    }
}

/* 段匹配：label 含段原样，或含"剥一级尾缀（区/县/市/旗）"后的段（用户输"朝阳区"可命中县名"朝阳"） */
static bool matchSeg(const char *label, const char *seg)
{
    if (strstr(label, seg))
        return true;
    size_t l = strlen(seg);
    if (l <= 3)
        return false;
    static const char *const SUF[] = {"\xE5\x8C\xBA", "\xE5\x8E\xBF", "\xE5\xB8\x82", "\xE6\x97\x97"}; /* 区/县/市/旗 */
    for (int i = 0; i < 4; i++)
    {
        size_t sl = strlen(SUF[i]);
        if (l > sl && memcmp(seg + l - sl, SUF[i], sl) == 0)
        {
            char tmp[WXCITY_NAME_CAP];
            memcpy(tmp, seg, l - sl);
            tmp[l - sl] = 0;
            if (strstr(label, tmp))
                return true;
        }
    }
    return false;
}

int wxcity_search(const char *const *segs, int nSegs, WxCityHit *out, int limit, bool *truncated)
{
    if (truncated)
        *truncated = false;
    if (!segs || nSegs <= 0 || !out || limit <= 0)
        return 0;

    char prov[WXCITY_NAME_CAP], city[WXCITY_NAME_CAP], cnty[WXCITY_NAME_CAP];
    char label[WXCITY_LABEL_CAP];

    /* 输出 = [精确名区 | 其余区]：精确名记录（任一级名与任一段完全相等）按记录序
     * 排在前部，其余命中按记录序排在后部——与排序定案（精确名优先→省序→记录序）
     * 等价且无需维护隐藏键。 */
    int nExact = 0, nOther = 0;
    long total = 0;

    for (int k = 0; k < (int)WXCITY_COUNTY_N; k++)
    {
        uint16_t cOff = rdU16(&WXCITY_COUNTIES[k].off);
        uint8_t cLen = pgm_read_byte(&WXCITY_COUNTIES[k].len);
        uint16_t ci = rdU16(&WXCITY_COUNTIES[k].city);
        uint32_t code = rdU32(&WXCITY_COUNTIES[k].code);
        rdBlob(cOff, cLen, cnty, sizeof(cnty));
        uint16_t ciOff = rdU16(&WXCITY_CITIES[ci].off);
        uint8_t ciLen = pgm_read_byte(&WXCITY_CITIES[ci].len);
        uint16_t pi = rdU16(&WXCITY_CITIES[ci].prov);
        rdBlob(ciOff, ciLen, city, sizeof(city));
        uint16_t pOff = rdU16(&WXCITY_PROV_OFF[pi][0]);
        uint8_t pLen = pgm_read_byte(&WXCITY_PROV_OFF[pi][1]);
        rdBlob(pOff, pLen, prov, sizeof(prov));
        buildLabel(prov, city, cnty, label, sizeof(label));

        bool match = true;
        for (int s = 0; s < nSegs && match; s++)
            if (!matchSeg(label, segs[s]))
                match = false;
        if (!match)
            continue;
        total++;

        bool exact = false;
        for (int s = 0; s < nSegs && !exact; s++)
        {
            if (strcmp(prov, segs[s]) == 0 || strcmp(city, segs[s]) == 0 ||
                strcmp(cnty, segs[s]) == 0)
                exact = true;
        }

        WxCityHit hit;
        hit.code = code;
        strncpy(hit.label, label, sizeof(hit.label) - 1);
        hit.label[sizeof(hit.label) - 1] = 0;

        if (exact)
        {
            if (nExact < limit)
            {
                if (nExact + nOther >= limit && nOther > 0)
                    nOther--; /* 区满：挤掉其余区尾，保精确名 */
                if (nExact + nOther < limit)
                {
                    memmove(&out[nExact + 1], &out[nExact],
                            sizeof(WxCityHit) * (size_t)nOther);
                    out[nExact] = hit;
                    nExact++;
                }
                /* 精确名区已满（全为精确名）：本条按记录序截断丢弃 */
            }
        }
        else
        {
            if (nExact + nOther < limit)
            {
                out[nExact + nOther] = hit;
                nOther++;
            }
        }
    }

    int nOut = nExact + nOther;
    if (total > (long)nOut && truncated)
        *truncated = true;
    return nOut;
}

int wxcity_by_code(uint32_t code, WxCityHit *out)
{
    if (!out)
        return 0;
    char prov[WXCITY_NAME_CAP], city[WXCITY_NAME_CAP], cnty[WXCITY_NAME_CAP];
    for (int k = 0; k < (int)WXCITY_COUNTY_N; k++)
    {
        if (rdU32(&WXCITY_COUNTIES[k].code) != code)
            continue;
        uint16_t cOff = rdU16(&WXCITY_COUNTIES[k].off);
        uint8_t cLen = pgm_read_byte(&WXCITY_COUNTIES[k].len);
        uint16_t ci = rdU16(&WXCITY_COUNTIES[k].city);
        rdBlob(cOff, cLen, cnty, sizeof(cnty));
        uint16_t ciOff = rdU16(&WXCITY_CITIES[ci].off);
        uint8_t ciLen = pgm_read_byte(&WXCITY_CITIES[ci].len);
        uint16_t pi = rdU16(&WXCITY_CITIES[ci].prov);
        rdBlob(ciOff, ciLen, city, sizeof(city));
        uint16_t pOff = rdU16(&WXCITY_PROV_OFF[pi][0]);
        uint8_t pLen = pgm_read_byte(&WXCITY_PROV_OFF[pi][1]);
        rdBlob(pOff, pLen, prov, sizeof(prov));
        buildLabel(prov, city, cnty, out->label, sizeof(out->label));
        out->code = code;
        return 1;
    }
    return 0;
}
