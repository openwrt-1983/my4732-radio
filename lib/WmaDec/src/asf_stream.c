/*
 * asf_stream.c — ASF 容器 push 版流式解析实现（详见 asf_stream.h）
 *
 * packet 层解析逻辑按 Rockbox libasf asf_read_packet（GPLv2, Dave Chapman 2007）
 * 逐语义移植；对象树解析为本模块新写（流式子对象遍历，含 Header Extension
 * 嵌套一层）。缓冲全走 wma_arena（PSRAM）。
 */
#include "LogGate.h" /* 2.26.13 global log gate */
#include "asf_stream.h"
#include <stdio.h>
#if !defined(WMADEC_NATIVE) && !defined(SIM_BUILD)
#include <esp_heap_caps.h>
#endif
#ifdef WMADEC_NATIVE
static int s_pktTraceN = 0;
#define PKT_TRACE(...) do { if (s_pktTraceN < 40) { FILE *_g = fopen("wma_pkt_trace.txt", "a"); if (_g) { s_pktTraceN++; fprintf(_g, __VA_ARGS__); fclose(_g); } } } while (0)
#else
#define PKT_TRACE(...) do {} while (0)
#endif
#include "wma_mem.h"

/* ---- 对象 GUID（文件内 little-endian 字节序） ---- */
static const uint8_t GUID_HEADER[16] = {
    0x30, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11,
    0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C};
static const uint8_t GUID_FILE_PROP[16] = {
    0xA1, 0xDC, 0xAB, 0x8C, 0x47, 0xA9, 0xCF, 0x11,
    0x8E, 0xE4, 0x00, 0xC0, 0x0C, 0x20, 0x53, 0x65};
static const uint8_t GUID_STREAM_PROP[16] = {
    0x91, 0x07, 0xDC, 0xB7, 0xB7, 0xA9, 0xCF, 0x11,
    0x8E, 0xE6, 0x00, 0xC0, 0x0C, 0x20, 0x53, 0x65};
static const uint8_t GUID_HDR_EXT[16] = {
    0xB5, 0x03, 0xBF, 0x5F, 0x2E, 0xA9, 0xCF, 0x11,
    0x8E, 0xE3, 0x00, 0xC0, 0x0C, 0x20, 0x53, 0x65};
static const uint8_t GUID_DATA[16] = {
    0x36, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11,
    0xA6, 0xD9, 0x00, 0xAA, 0x00, 0x62, 0xCE, 0x6C};

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t *p)
{
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

#define GETLEN2b(bits) (((bits) == 0x03) ? 4 : (bits))

/* GETVALUE2b（asf.c 同款）：按 2bit 编码宽度取值（0=0/1=1B/2=2B/3=4B，小端） */
#define GETVALUE2b_V(bits, data) \
    (((bits) != 0x03) ? ((bits) != 0x02) ? ((bits) != 0x01) ? 0 : (uint32_t)(*(data)) : (uint32_t)rd16((const uint8_t *)(data)) : rd32((const uint8_t *)(data)))

/* packet 音频缓冲上限（packet_size 防御性封顶 64KB；三体 CBR=定长 packet_size） */
#define ASF_PACKET_MAX 65536

int asf_st_init(AsfStream *as, asf_audio_cb cb, void *user)
{
    memset(as, 0, sizeof(*as));
    as->on_audio = cb;
    as->on_header = NULL;
    as->user = user;
    as->state = 0;
    as->audio_learn = -1; /* v3.0：音频流号由首个非空 payload 自学习 */
    /* packet/聚拢缓冲延后到 header 解析出 packet_size 再分配 */
    return 0;
}

void asf_st_set_header_cb(AsfStream *as, asf_header_cb cb)
{
    if (as)
        as->on_header = cb;
}

/* ---- Stream Properties：从 body 现场定位 WAVEFORMATEX 并填 wfx ----
 * bp=对象 body 起点（24B 对象头已剥离，size=body_have+24）：WAVEFORMATEX 位于
 * 对象内 offset 74 = body 内 50；实测三体样本 fmt_tag 在对象内 78（body 内 54，
 * datalen 域前 4B 对齐差）——现场扫 fmt_tag=0x160/0x161/0x162 兜底定位 */
static int parse_stream_prop(AsfStream *as, const uint8_t *bp, uint32_t size)
{
    uint32_t avail = size - 74;
    const uint8_t *p = bp + 50;
    const uint8_t *fmt = NULL;
    for (uint32_t k = 0; k + 18 <= avail; k++)
    {
        uint16_t ft = rd16(p + k);
        if (ft == 0x160 || ft == 0x161 || ft == 0x162)
        {
            uint16_t ch = rd16(p + k + 2);
            uint32_t rate = rd32(p + k + 4);
            if ((ch == 1 || ch == 2) && rate >= 4000 && rate <= 96000)
            {
                fmt = p + k;
                break;
            }
        }
    }
    if (!fmt)
        return ASF_ERROR_INVALID_OBJECT;
    as->wfx.codec_id = rd16(fmt);
    as->wfx.channels = rd16(fmt + 2);
    as->wfx.rate = rd32(fmt + 4);
    as->wfx.bitrate = rd32(fmt + 8); /* nAvgBytesPerSec（字节/秒） */
    as->wfx.blockalign = rd16(fmt + 12);
    as->wfx.bitspersample = rd16(fmt + 14);
    uint16_t cb = rd16(fmt + 16);
    as->wfx.datalen = cb > 46 ? 46 : cb;
    memcpy(as->wfx.data, fmt + 18, as->wfx.datalen);
    return 0;
}

/* v3.0 复审❌-C：packet 收集缓冲模块级单例（原每实例 arena_take 跨曲只增不放，
 * 约 20 曲后 arena 耗尽连播死）。单 Audio 实例=单 AsfStream 顺序使用，与
 * wma_api s_convBuf 同安全前提；容量按新曲 packet_size 重置（不同文件不同
 * packet_size 时以更大者保留，缓冲按各自 cap 限界使用不越界）。 */
static uint8_t *s_pktBuf = NULL;
static uint8_t *s_audioAcc = NULL;
static uint32_t s_pktBufCap = 0;

static int alloc_packet_bufs(AsfStream *as)
{
    uint32_t cap = as->wfx.packet_size;
    if (cap == 0 || cap > ASF_PACKET_MAX)
        return ASF_ERROR_INVALID_VALUE;
    if (cap > s_pktBufCap)
    { /* 需要更大缓冲：重新 take（旧块遗留在 arena 属可接受浪费——只发生在
       * 换更大 packet_size 的文件时，通常恒定） */
        s_pktBuf = (uint8_t *)wma_arena_take(cap);
        s_audioAcc = (uint8_t *)wma_arena_take(cap);
        if (!s_pktBuf || !s_audioAcc)
            return ASF_ERROR_OUTOFMEM;
        s_pktBufCap = cap;
    }
    as->packet_buf = s_pktBuf;
    as->audio_acc = s_audioAcc;
    {
        static bool s_mapOnce = false;
        if (!s_mapOnce)
        {
            s_mapOnce = true;
            LOG_CPRINTF("[wdav-map] pkt=%p..%p acc=%p..%p\n", (void *)s_pktBuf,
                   (void *)(s_pktBuf + cap), (void *)s_audioAcc, (void *)(s_audioAcc + cap));
        }
    }
    as->packet_buf_cap = cap; /* 逻辑容量=本曲 packet_size（≤物理缓冲） */
    as->audio_acc_cap = cap;
    return 0;
}

/* ---- packet 解析（照 asf_read_packet 语义；输入=整包 buffer，length=包长） ---- */
static int parse_packet(AsfStream *as, const uint8_t *buf, uint32_t length)
{
    uint8_t tmp8, packet_flags, packet_property;
    int ec_length, opaque_data, ec_length_type;
    int datalen;
    uint8_t data[18];
    uint32_t padding_length;
    uint16_t payload_count;
    int payload_length_type;
    uint32_t payload_hdrlen;
    int payload_datalen;
    int multiple;
    uint32_t replicated_length;
    uint32_t bytesread = 0;
    const uint8_t *p = buf;
    uint32_t pos = 0;
    uint32_t dbgPk = as->audio_bytes_out / 1114;

    tmp8 = p[pos++];
    bytesread++;
    if (tmp8 & 0x80)
    {
        /* EC 前缀形态（Rockbox 样本通例）：0x82=type0/opaque0/len2 */
        ec_length = tmp8 & 0x0f;
        opaque_data = (tmp8 >> 4) & 0x01;
        ec_length_type = (tmp8 >> 5) & 0x03;
        if (ec_length_type != 0x00 || opaque_data != 0 || ec_length != 0x02)
            return ASF_ERROR_INVALID_VALUE;
        pos += ec_length; /* ec_data 跳过 */
        bytesread += ec_length;
        if (pos + 2 > length)
            return ASF_ERROR_EOF;
        packet_flags = p[pos++];
        packet_property = p[pos++];
        bytesread += 2;
    }
    else
    {
        /* 无 EC 形态（三体实测：首字节即 LengthTypeFlags；Rockbox asf.c 硬编码
         * 0x82 不覆盖此形态，移植放宽） */
        packet_flags = tmp8;
        if (pos + 1 > length)
            return ASF_ERROR_EOF;
        packet_property = p[pos++];
        bytesread++;
    }

    datalen = GETLEN2b((packet_flags >> 1) & 0x03) +
              GETLEN2b((packet_flags >> 3) & 0x03) +
              GETLEN2b((packet_flags >> 5) & 0x03) + 6;
    if (datalen > (int)sizeof(data) || pos + datalen > length)
        return ASF_ERROR_INVALID_LENGTH;
    memcpy(data, p + pos, datalen);
    pos += datalen;
    bytesread += datalen;

    const uint8_t *datap = data;
    /* length 域（asf.c 原语义：<packet_size 时差额并入 padding——CBR 定长收集
     * 侧恒按 packet_size 取包，此处读出仅对账防御） */
    (void)GETVALUE2b_V((packet_flags >> 5) & 0x03, datap);
    datap += GETLEN2b((packet_flags >> 5) & 0x03);
    /* sequence 域（未用） */
    datap += GETLEN2b((packet_flags >> 1) & 0x03);
    padding_length = GETVALUE2b_V((packet_flags >> 3) & 0x03, datap);
    datap += GETLEN2b((packet_flags >> 3) & 0x03);
    /* send_time(4)/duration(2) 未用 */

    if (packet_flags & 0x01)
    {
        if (pos + 1 > length)
            return ASF_ERROR_EOF;
        tmp8 = p[pos++];
        payload_count = tmp8 & 0x3f;
        payload_length_type = (tmp8 >> 6) & 0x03;
        bytesread++;
    }
    else
    {
        payload_count = 1;
        payload_length_type = 0x02;
    }

    if (bytesread > length)
        return ASF_ERROR_INVALID_LENGTH;

    uint32_t audio_len = 0;
    for (uint16_t i = 0; i < payload_count; i++)
    {
        if (pos + 1 > length)
            return ASF_ERROR_EOF;
        int stream_id = p[pos] & 0x7f;
        pos++;
        bytesread++;

        payload_hdrlen = GETLEN2b(packet_property & 0x03) +
                         GETLEN2b((packet_property >> 2) & 0x03) +
                         GETLEN2b((packet_property >> 4) & 0x03);
        if (payload_hdrlen > (int)sizeof(data) || pos + payload_hdrlen > length)
            return ASF_ERROR_INVALID_LENGTH;
        /* 三段字段（media_obj_num/obj_offset/replicated_len）现场读，宽度合计
         * =payload_hdrlen（asf.c 同款计账）；数据量只加 replicated_length */
        bytesread += payload_hdrlen;
        (void)GETVALUE2b_V((packet_property >> 4) & 0x03, p + pos);
        pos += GETLEN2b((packet_property >> 4) & 0x03);
        (void)GETVALUE2b_V((packet_property >> 2) & 0x03, p + pos);
        pos += GETLEN2b((packet_property >> 2) & 0x03);
        replicated_length = GETVALUE2b_V(packet_property & 0x03, p + pos);
        pos += GETLEN2b(packet_property & 0x03);
        if (replicated_length && pos + replicated_length > length)
            return ASF_ERROR_INVALID_LENGTH;
        if (replicated_length >= 8)
        {
            /* v3.0（ffmpeg asfdec 语义）：replic≥8=obj_size(4)+frag_timestamp(4)+扩展，
             * 音频数据从 replic 末尾起——Rockbox asf.c 只处理 repl==1，本文件
             * （三体实测 repl=8）必须按 ffmpeg 路径跳过 */
            pos += replicated_length;
        }
        else
        {
            pos += replicated_length;
            if (replicated_length == 1)
                pos++; /* asf.c 同款：replicated=1 的 1 字节修正位 */
        }
        bytesread += replicated_length;

        multiple = packet_flags & 0x01;
        if (multiple)
        {
            int x = GETLEN2b(payload_length_type);
            if (x != 2)
                return ASF_ERROR_INVALID_VALUE; /* multiple 形态 datalen 恒为 word */
            if (pos + x > length)
                return ASF_ERROR_EOF;
            payload_datalen = (int)GETVALUE2b_V(payload_length_type, p + pos);
            pos += x;
            bytesread += x;
        }
        else
        {
            payload_datalen = (int)(length - bytesread - padding_length);
        }

        PKT_TRACE("seg sid=%d repl=%u dlen=%d pos=%u br=%u pad=%u audio=%u\n",
                  stream_id, replicated_length, payload_datalen, pos, bytesread, padding_length, audio_len);
        if (as->audio_gate && stream_id == as->wfx.audiostream)
        {
            if (payload_datalen < 0 || pos + (uint32_t)payload_datalen > length)
                return ASF_ERROR_INVALID_LENGTH;
            if (audio_len + (uint32_t)payload_datalen > as->audio_acc_cap)
                return ASF_ERROR_INVALID_LENGTH;
            memcpy(as->audio_acc + audio_len, p + pos, (uint32_t)payload_datalen);
            audio_len += (uint32_t)payload_datalen;
        }
        else if (as->audio_gate && as->audio_learn < 0 && payload_datalen > 0)
        {
            /* v3.0 音频流号自学习：首个非空 payload 的 sid 锁定（三体实测
             * StreamProp flags 域偏移与 spec 不符读出 8，真实音频流=1） */
            as->audio_learn = stream_id;
            as->wfx.audiostream = stream_id;
            PKT_TRACE("learn sid=%d\\n", stream_id);
            if (payload_datalen < 0 || pos + (uint32_t)payload_datalen > length)
                return ASF_ERROR_INVALID_LENGTH;
            if (audio_len + (uint32_t)payload_datalen > as->audio_acc_cap)
                return ASF_ERROR_INVALID_LENGTH;
            memcpy(as->audio_acc + audio_len, p + pos, (uint32_t)payload_datalen);
            audio_len += (uint32_t)payload_datalen;
        }
        pos += (uint32_t)payload_datalen;
        bytesread += (uint32_t)payload_datalen;
    }

    if (audio_len > 0 && as->on_audio)
        as->on_audio(as->audio_acc, (int)audio_len, as->user);
    as->audio_bytes_out += audio_len;
    return 0;
}

/* ---- header 阶段：子对象流式遍历（hdr_buf 64B 装不下整头，逐对象推进） ----
 * 层级：顶层序列（终点=hdr_total 绝对 fed）与 Header Extension data（嵌套一层） */

/* 从输入取 n 字节（返回实取） */
static int hdr_take(AsfStream *as, const uint8_t **data, size_t *len, uint8_t *dst, uint32_t n)
{
    uint32_t take = (uint32_t)*len < n ? (uint32_t)*len : n;
    memcpy(dst, *data, take);
    *data += take;
    *len -= take;
    as->bytes_fed += take;
    return (int)take;
}

/* 丢弃 n 字节 */
static void hdr_skip(AsfStream *as, const uint8_t **data, size_t *len, uint32_t n)
{
    uint32_t take = (uint32_t)*len < n ? (uint32_t)*len : n;
    *data += take;
    *len -= take;
    as->bytes_fed += take;
}

/* 24B 对象头收齐后的分类：设置 body_need（0=body 全丢） */
static int hdr_obj_head(AsfStream *as)
{
    const uint8_t *g = as->hdr_objhead;
    uint64_t sz = rd64(g + 16);
    if (sz < 24 || sz > (1u << 30))
        return ASF_ERROR_OBJECT_SIZE;
    as->hdr_body_have = 0;
    as->hdr_body_need = 0;
    if (memcmp(g, GUID_FILE_PROP, 16) == 0)
    {
        as->hdr_body_need = sz - 24 < sizeof(as->hdr_body) ? (uint32_t)(sz - 24) : sizeof(as->hdr_body);
    }
    else if (memcmp(g, GUID_STREAM_PROP, 16) == 0)
    {
        if (sz - 24 > sizeof(as->hdr_body))
            return ASF_ERROR_OBJECT_SIZE; /* Stream Properties 正常 ~140B */
        as->hdr_body_need = (uint32_t)(sz - 24);
    }
    else if (memcmp(g, GUID_HDR_EXT, 16) == 0)
    {
        as->hdr_body_need = 22; /* 只收 datalen@body18..22 + 保留区；data 从 body22 起 */
    }
    else if (memcmp(g, GUID_DATA, 16) == 0)
    {
        return ASF_ERROR_INVALID_OBJECT; /* data 对象不该出现在 header 序列 */
    }
    /* 其他对象（Content Description/Codec List 等）：body 全丢 */
    return 0;
}

/* body 收齐后的解析与层级推进 */
static int hdr_obj_body(AsfStream *as)
{
    const uint8_t *g = as->hdr_objhead;
    uint64_t sz = rd64(g + 16);
    if (memcmp(g, GUID_FILE_PROP, 16) == 0 && as->hdr_body_have >= 88 - 24)
    {
        as->play_dur_100ns = rd64(as->hdr_body + 40); /* 对象内 64 - 24 头 */
        uint32_t ps = rd32(as->hdr_body + 68);        /* 对象内 92 - 24 */
        as->wfx.packet_size = ps ? ps : rd32(as->hdr_body + 72); /* 96-24 */
    }
    else if (memcmp(g, GUID_STREAM_PROP, 16) == 0)
    {
        int r = parse_stream_prop(as, as->hdr_body, as->hdr_body_have + 24);
        if (r != 0)
            return r;
        /* audio stream number = Stream Properties flags 低 7 位（对象内 68..70 =
         * body 内 44..46；三体实测 93——wma_api 原 1 初值在多流文件必空转） */
        as->wfx.audiostream = rd16(as->hdr_body + 44) & 0x7f;
    }
    else if (memcmp(g, GUID_HDR_EXT, 16) == 0)
    {
        uint32_t dl = rd32(as->hdr_body + 18); /* body 内 18 = 对象内 42 */
        if (as->hdr_depth != 0)
            return ASF_ERROR_INVALID_OBJECT;
        as->hdr_depth = 1;
        as->hdr_child_end = as->bytes_fed + dl; /* ext data 序列终点（绝对 fed） */
    }
    (void)sz;
    return 0;
}

/* header 遍历主循环；返回 1=header 完成 0=需更多数据 <0=错误 */
static int hdr_feed(AsfStream *as, const uint8_t **data, size_t *len)
{
    while (*len > 0)
    {
        /* 层结束判定必须先于取对象头（否则多读下一段 24B：上一版在此越界吃掉
         * data object 头致 GUID 失配 fatal） */
        if (as->bytes_fed >= as->hdr_child_end)
        {
            if (as->hdr_depth == 1)
            { /* 退出 ext 层，回顶层 */
                as->hdr_depth = 0;
                as->hdr_child_end = as->hdr_total;
                continue;
            }
            return 1; /* 顶层结束：header 完成 */
        }
        if (as->hdr_mode == 0)
        { /* 收对象头 24B */
            uint32_t want = 24 - as->hdr_objhead_have;
            int got = hdr_take(as, data, len, as->hdr_objhead + as->hdr_objhead_have, want);
            as->hdr_objhead_have += got;
            if (as->hdr_objhead_have < 24)
                return 0;
            int r = hdr_obj_head(as);
            if (r != 0)
                return r;
            as->hdr_mode = 1;
        }
        else
        { /* 收 body（关心对象入缓冲，其余丢弃） */
            uint32_t want = as->hdr_body_need - as->hdr_body_have;
            if (want > 0)
            {
                int got = hdr_take(as, data, len, as->hdr_body + as->hdr_body_have, want);
                as->hdr_body_have += (uint32_t)got;
            }
            if (as->hdr_body_have < as->hdr_body_need)
                return 0;
            /* 剩余 body 丢弃到对象尾 */
            uint64_t sz = rd64(as->hdr_objhead + 16);
            uint64_t objEnd = as->bytes_fed + (sz - 24 - as->hdr_body_need);
            if (objEnd > as->bytes_fed)
                hdr_skip(as, data, len, (uint32_t)(objEnd - as->bytes_fed));
            int r = hdr_obj_body(as);
            if (r != 0)
                return r;
            as->hdr_mode = 0;
            as->hdr_objhead_have = 0;
        }
    }
    return 0;
}

int asf_st_feed(AsfStream *as, const uint8_t *data, size_t len)
{
    while (len > 0)
    {
        if (as->state == 3)
            return 0;
        if (as->state == 0)
        { /* header */
            if (as->hdr_total == 0)
            { /* 30B 前缀：GUID16+size8+count4+resv2 */
                uint32_t want = 30 - as->hdr_have;
                uint32_t take = (uint32_t)len < want ? (uint32_t)len : want;
                memcpy(as->hdr_buf + as->hdr_have, data, take);
                as->hdr_have += (int)take;
                data += take;
                len -= take;
                as->bytes_fed += take;
                if (as->hdr_have < 30)
                    return 0;
                if (memcmp(as->hdr_buf, GUID_HEADER, 16) != 0)
                    return ASF_ERROR_INVALID_OBJECT;
                as->hdr_total = (uint32_t)rd64(as->hdr_buf + 16);
                if (as->hdr_total < 30 || as->hdr_total > 10 * 1024 * 1024)
                    return ASF_ERROR_OBJECT_SIZE;
                as->hdr_child_end = as->hdr_total;
                as->hdr_mode = 0;
                as->hdr_depth = 0;
                as->hdr_objhead_have = 0;
                continue;
            }
            int r = hdr_feed(as, &data, &len);
            if (r < 0)
                return r;
            if (r == 0)
                return 0;
            /* header 完成：校验关键字段并进入 data_hdr */
            if (as->wfx.packet_size == 0 || as->wfx.codec_id == 0)
                return ASF_ERROR_INVALID_OBJECT;
            r = alloc_packet_bufs(as);
            if (r != 0)
                return r;
            as->state = 1;
            as->hdr_have = 0;
            /* v3.2：header 就绪即刻通知上层 init+开音频门——否则本趟 feed 里
             * 紧随头部的头几个 packet 会因门未开被整包丢弃（丢几个取决于喂入块大小） */
            if (as->on_header)
                as->on_header(as->user);
        }
        else if (as->state == 1)
        { /* data object 头 50B：GUID16+size8+FileID16+TotalDataPackets8+Reserved2 */
            uint32_t want = 50 - as->hdr_have;
            uint32_t take = (uint32_t)len < want ? (uint32_t)len : want;
            memcpy(as->hdr_buf + as->hdr_have, data, take);
            as->hdr_have += (int)take;
            data += take;
            len -= take;
            as->bytes_fed += take;
            if (as->hdr_have < 50)
                return 0;
            if (memcmp(as->hdr_buf, GUID_DATA, 16) != 0)
                return ASF_ERROR_INVALID_OBJECT;
            as->data_packets = rd64(as->hdr_buf + 40); /* TotalDataPackets 8B @40..48 */
            as->first_packet_off = (uint32_t)as->bytes_fed;
#ifdef WMADEC_NATIVE
            { /* v3.0 排查：data hdr 完成现场 */
                FILE *_g = fopen("wma_pkt_trace.txt", "a");
                if (_g)
                {
                    fprintf(_g, "datahdr done fed=%llu firstPkt=%u dhdr[:16]=%02x %02x %02x %02x %02x %02x %02x %02x\n",
                            (unsigned long long)as->bytes_fed, as->first_packet_off,
                            as->hdr_buf[0], as->hdr_buf[1], as->hdr_buf[2], as->hdr_buf[3],
                            as->hdr_buf[4], as->hdr_buf[5], as->hdr_buf[6], as->hdr_buf[7]);
                    fclose(_g);
                }
            }
#endif
            as->state = 2;
            as->hdr_have = 0;
        }
        else
        { /* packets：CBR 定长整包收集 → 解析交付 */
            uint32_t want = as->pkt_len_total ? (as->pkt_prefix_have < as->pkt_len_total ? as->pkt_len_total - as->pkt_prefix_have : 0) : 0;
            if (as->pkt_state == 0)
            { /* 1B 前缀（0x82 同步探测） */
                uint8_t c = data[0];
                data++;
                len--;
                as->bytes_fed++;
                if (c != 0x82)
                {
                    as->err_count++;
                    if (as->err_count > 5)
                        return ASF_ERROR_INVALID_OBJECT;
                    continue; /* 跳一字节重同步（错包容忍） */
                }
                as->pkt_prefix[0] = c;
                as->pkt_prefix_have = 1;
                as->pkt_state = 1;
                as->pkt_len_total = as->wfx.packet_size;
                want = as->pkt_len_total - 1;
            }
            uint32_t take = (uint32_t)len < want ? (uint32_t)len : want;
            if (take > 0)
            {
                memcpy(as->packet_buf + as->pkt_prefix_have, data, take);
                as->pkt_prefix_have += take;
                data += take;
                len -= take;
                as->bytes_fed += take;
            }
            if (as->pkt_prefix_have >= as->pkt_len_total)
            {
                as->packet_buf[0] = as->pkt_prefix[0]; /* v3.0：前缀字节并入缓冲（此前 parse_packet 读到 arena 清零的 buf[0]=0x00，走错无 EC 分支） */
                int r = parse_packet(as, as->packet_buf, as->pkt_len_total);
#ifdef WDAV_DIAG
                if (!heap_caps_check_integrity_all(true))
                    LOG_CPRINTF("[wdav] CORRUPT after pkt parse r=%d cap=%u\n", r, as->audio_acc_cap);
                wma_arena_verify();
#endif
                if (r != 0)
                {
                    as->err_count++;
                    if (as->err_count > 5)
                        return r < 0 ? r : ASF_ERROR_INVALID_OBJECT;
                    /* 错包容忍：丢整包继续（降级优先于中断） */
                }
                else
                {
                    as->err_count = 0;
                }
                as->pkt_state = 0;
                as->pkt_prefix_have = 0;
                as->pkt_len_total = 0;
            }
        }
    }
    return 0;
}

void asf_st_eos(AsfStream *as)
{
    as->state = 3;
}

int asf_st_header_ready(const AsfStream *as)
{
    return as->state >= 1;
}
