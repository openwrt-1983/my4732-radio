/**
 * @file test_main.cpp
 * @brief DLNA 渲染器纯逻辑核单元测试（native + Unity）
 *
 * 运行：pio test -e native
 * 覆盖：docs/DLNA音频渲染器方案.md §5.1 DlnaLogic.h 全函数——SOAPACTION 分派/
 * XML 提取与转义/DMR 状态机（含互审 P1-4 幂等语义与 A6 防循环约束）/时长音量映射/
 * UDN 推导/SSDP 应答与 NOTIFY 构造/SOAP 响应与故障形状（互审 P2-4）。
 */
#include <stdint.h>
#include <string.h>
#include "../../../../lib/Dlna/DlnaLogic.h"
/* §9 刀D4：SCPD 静态表在 dlna_xml.c（纯 C 无 IDF 依赖，直 include 进本 TU 测） */
#include "../../../../lib/Dlna/src/dlna_xml.c"
#include <unity.h>

void setUp(void) {}
void tearDown(void) {}

/* ===== SOAPACTION 分派 ===== */
void test_soapaction_parse_ok(void)
{
    DlnaService svc = DLNA_SVC_NONE;
    DlnaAction act = DLNA_A_NONE;
    TEST_ASSERT_TRUE(dlnaSoapActionParse(
        "urn:schemas-upnp-org:service:AVTransport:1#SetAVTransportURI", &svc, &act));
    TEST_ASSERT_EQUAL_INT(DLNA_SVC_AVTRANSPORT, svc);
    TEST_ASSERT_EQUAL_INT(DLNA_A_SET_URI, act);

    TEST_ASSERT_TRUE(dlnaSoapActionParse(
        "urn:schemas-upnp-org:service:RenderingControl:1#SetVolume", &svc, &act));
    TEST_ASSERT_EQUAL_INT(DLNA_SVC_RENDERING_CONTROL, svc);
    TEST_ASSERT_EQUAL_INT(DLNA_A_SET_VOLUME, act);

    TEST_ASSERT_TRUE(dlnaSoapActionParse(
        "urn:schemas-upnp-org:service:ConnectionManager:1#GetProtocolInfo", &svc, &act));
    TEST_ASSERT_EQUAL_INT(DLNA_SVC_CONNECTION_MGR, svc);
    TEST_ASSERT_EQUAL_INT(DLNA_A_GET_PROTOCOL_INFO, act);

    TEST_ASSERT_TRUE(dlnaSoapActionParse(
        "urn:schemas-upnp-org:service:AVTransport:1#GetTransportInfo", &svc, &act));
    TEST_ASSERT_EQUAL_INT(DLNA_A_GET_TRANSPORT_INFO, act);
}

void test_soapaction_parse_quoted(void)
{
    /* UPnP 规范形态：SOAPACTION 头值带双引号（BubbleUPnP/VLC 实发；2.23.137 真机修复） */
    DlnaService svc = DLNA_SVC_NONE;
    DlnaAction act = DLNA_A_NONE;
    TEST_ASSERT_TRUE(dlnaSoapActionParse(
        "\"urn:schemas-upnp-org:service:AVTransport:1#SetAVTransportURI\"", &svc, &act));
    TEST_ASSERT_EQUAL_INT(DLNA_SVC_AVTRANSPORT, svc);
    TEST_ASSERT_EQUAL_INT(DLNA_A_SET_URI, act);
    TEST_ASSERT_TRUE(dlnaSoapActionParse(
        " \"urn:schemas-upnp-org:service:RenderingControl:1#SetVolume\" ", &svc, &act));
    TEST_ASSERT_EQUAL_INT(DLNA_A_SET_VOLUME, act);
    /* 带引号但版本不符仍拒绝 */
    TEST_ASSERT_FALSE(dlnaSoapActionParse(
        "\"urn:schemas-upnp-org:service:AVTransport:2#Play\"", &svc, &act));
}

void test_header_find_endtoend(void)
{
    /* 端到端（2.23.138）：完整 CRLF 报文→dlnaHeaderFind→SOAPACTION 剥引号→分派。
     * 137 的 getHeader p[-2] 笔误使此链在真机恒断而单测全绿——getHeader 提纯入测面。 */
    char req[] = "POST /ctrl/AVTransport HTTP/1.1\r\n"
                 "HOST: 192.168.68.16:49152\r\n"
                 "CONTENT-LENGTH: 287\r\n"
                 "SOAPACTION: \"urn:schemas-upnp-org:service:AVTransport:1#SetAVTransportURI\"\r\n"
                 "\r\n"
                 "<s:Envelope>body</s:Envelope>";
    char out[160];
    TEST_ASSERT_TRUE(dlnaHeaderFind(req, "SOAPACTION", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING(
        "\"urn:schemas-upnp-org:service:AVTransport:1#SetAVTransportURI\"", out);
    TEST_ASSERT_TRUE(dlnaHeaderFind(req, "CONTENT-LENGTH", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("287", out);
    TEST_ASSERT_TRUE(dlnaHeaderFind(req, "Host", out, sizeof(out))); /* 头名大小写不敏感 */
    TEST_ASSERT_EQUAL_STRING("192.168.68.16:49152", out);
    TEST_ASSERT_FALSE(dlnaHeaderFind(req, "X-Not-There", out, sizeof(out)));
    /* 提取→分派整链 */
    DlnaService svc = DLNA_SVC_NONE;
    DlnaAction act = DLNA_A_NONE;
    TEST_ASSERT_TRUE(dlnaHeaderFind(req, "SOAPACTION", out, sizeof(out)));
    TEST_ASSERT_TRUE(dlnaSoapActionParse(out, &svc, &act));
    TEST_ASSERT_EQUAL_INT(DLNA_A_SET_URI, act);
}

/* ===== §7.9 刀D：Seek/SetNext 解析+门+DIDL 反转义+SCPD 静态表 ===== */
void test_soapaction_seek_setnext(void)
{
    DlnaService svc = DLNA_SVC_NONE;
    DlnaAction act = DLNA_A_NONE;
    TEST_ASSERT_TRUE(dlnaSoapActionParse(
        "\"urn:schemas-upnp-org:service:AVTransport:1#Seek\"", &svc, &act));
    TEST_ASSERT_EQUAL_INT(DLNA_SVC_AVTRANSPORT, svc);
    TEST_ASSERT_EQUAL_INT(DLNA_A_SEEK, act);
    TEST_ASSERT_TRUE(dlnaSoapActionParse(
        "\"urn:schemas-upnp-org:service:AVTransport:1#SetNextAVTransportURI\"", &svc, &act));
    TEST_ASSERT_EQUAL_INT(DLNA_A_SET_NEXT_URI, act);
}

void test_seek_gate(void)
{
    /* ext 不在 → 701；目标负 → 711；不可定位 → 710；越界 → 711；放行 → 0 */
    TEST_ASSERT_EQUAL_INT(701, dlnaSeekGate(false, true, 200, 200, 100));
    TEST_ASSERT_EQUAL_INT(711, dlnaSeekGate(true, true, 200, 200, -1));
    TEST_ASSERT_EQUAL_INT(710, dlnaSeekGate(true, false, 200, 200, 100));
    /* 双源时长容差：didDur 220 / extDur 200，target 210 放行（控制在元数据内） */
    TEST_ASSERT_EQUAL_INT(0, dlnaSeekGate(true, true, 220, 200, 210));
    TEST_ASSERT_EQUAL_INT(711, dlnaSeekGate(true, true, 220, 200, 221));
    /* 双源皆 0=时长未知=710 语义由 seekable 承担；这里门判越界 711 */
    TEST_ASSERT_EQUAL_INT(711, dlnaSeekGate(true, true, 0, 0, 5));
    TEST_ASSERT_EQUAL_INT(0, dlnaSeekGate(true, true, 200, 200, 0)); /* 0 秒合法 */
}

void test_didl_parse_escaped(void)
{
    /* 互审 P1-7：规范控制点发转义 DIDL——反转义后须解析出标题/艺术家/专辑/时长 */
    char meta[600];
    snprintf(meta, sizeof(meta),
             "&lt;DIDL-Lite xmlns=\"urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/\"&gt;"
             "&lt;item&gt;&lt;dc:title&gt;晴天&lt;/dc:title&gt;"
             "&lt;upnp:artist&gt;周杰伦&lt;/upnp:artist&gt;"
             "&lt;upnp:album&gt;叶惠美&lt;/upnp:album&gt;"
             "&lt;res duration=\"0:04:19\"&gt;http://a/b.mp3&lt;/res&gt;"
             "&lt;/item&gt;&lt;/DIDL-Lite&gt;");
    char title[96] = "x", artist[64] = "x", album[64] = "x";
    uint32_t dur = 0;
    dlnaDidlParse(meta, sizeof(meta), title, sizeof(title), artist, sizeof(artist),
                  album, sizeof(album), &dur);
    TEST_ASSERT_EQUAL_STRING("晴天", title);
    TEST_ASSERT_EQUAL_STRING("周杰伦", artist);
    TEST_ASSERT_EQUAL_STRING("叶惠美", album);
    TEST_ASSERT_EQUAL_UINT32(259, dur);
    /* 字段缺失：只清不写 */
    snprintf(meta, sizeof(meta), "&lt;item&gt;&lt;/item&gt;");
    title[0] = 'x';
    dlnaDidlParse(meta, sizeof(meta), title, sizeof(title), NULL, 0, NULL, 0, NULL);
    TEST_ASSERT_EQUAL_STRING("", title);
    /* XML 实体值反转义（歌名带 &） */
    snprintf(meta, sizeof(meta),
             "&lt;item&gt;&lt;dc:title&gt;A &amp;amp; B&lt;/dc:title&gt;&lt;/item&gt;");
    dlnaDidlParse(meta, sizeof(meta), title, sizeof(title), NULL, 0, NULL, 0, NULL);
    TEST_ASSERT_EQUAL_STRING("A & B", title);
}

void test_scpd_ref_shape(void)
{
    /* §7.9 刀D4：全参数 SCPD 静态表——AVT 声明 Seek/SetNext 与 GetPositionInfo 8 出参；
     * 未实现动作（GetCurrentConnectionIDs）从 CM 移除 */
    const char *avt = dlnaXmlScpdRef(0);
    TEST_ASSERT_TRUE(avt && strlen(avt) > 4000);
    TEST_ASSERT_TRUE(strstr(avt, "<name>Seek</name>") != NULL);
    TEST_ASSERT_TRUE(strstr(avt, "<name>SetNextAVTransportURI</name>") != NULL);
    TEST_ASSERT_TRUE(strstr(avt, "<name>AbsTime</name>") != NULL);
    TEST_ASSERT_TRUE(strstr(avt, "<name>RelCount</name>") != NULL);
    TEST_ASSERT_TRUE(strstr(avt, "<allowedValue>REL_TIME</allowedValue>") != NULL);
    const char *cm = dlnaXmlScpdRef(2);
    TEST_ASSERT_TRUE(strstr(cm, "GetCurrentConnectionIDs") == NULL);
    TEST_ASSERT_TRUE(dlnaXmlScpdRef(7) == NULL);
    /* 兼容包装：动态拷出与直引等长 */
    char buf[8704]; /* AVT 全参数 SCPD 实测 8530B */
    TEST_ASSERT_EQUAL_UINT32(strlen(avt), dlnaXmlScpd(0, buf, sizeof(buf)));
}

void test_gena_lastchange(void)
{
    /* 2.23.139 D1：LastChange 事件体（已转义可直接嵌 propertyset） */
    char out[1024];
    size_t n = dlnaXmlLastChange(0, DMR_PLAYING, "http://x/a&amp;b.mp3", 0, 0, NULL,
                                 out, sizeof(out));
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_TRUE(strstr(out, "&lt;TransportState val=\"PLAYING\"/&gt;") != NULL);
    TEST_ASSERT_TRUE(strstr(out, "http://x/a&amp;b.mp3") != NULL);
    /* §7.9 刀D：时长>0 与动作集入事件 */
    n = dlnaXmlLastChange(0, DMR_PLAYING, NULL, 0, 225, "Play,Pause,Stop,Seek",
                          out, sizeof(out));
    TEST_ASSERT_TRUE(strstr(out, "&lt;CurrentTrackDuration val=\"0:03:45\"/&gt;") != NULL);
    TEST_ASSERT_TRUE(strstr(out, "&lt;CurrentTransportActions val=\"Play,Pause,Stop,Seek\"/&gt;") != NULL);
    n = dlnaXmlLastChange(0, DMR_PLAYING, NULL, 0, 0, NULL, out, sizeof(out));
    TEST_ASSERT_TRUE(strstr(out, "CurrentTrackDuration") == NULL); /* 0 时长不附 */
    n = dlnaXmlLastChange(1, 0, NULL, 50, 0, NULL, out, sizeof(out));
    TEST_ASSERT_TRUE(strstr(out, "RenderingControl") != NULL);
    TEST_ASSERT_TRUE(strstr(out, "val=\"50\"") != NULL);
    /* propertyset 信封 */
    n = dlnaXmlPropertySet("&lt;Event/&gt;", out, sizeof(out));
    TEST_ASSERT_TRUE(strstr(out, "<e:propertyset xmlns:e=\"urn:schemas-upnp-org:event-1-0\">") != NULL);
    TEST_ASSERT_TRUE(strstr(out, "<LastChange>&lt;Event/&gt;</LastChange>") != NULL);
}

void test_soapaction_parse_rejects(void)
{
    DlnaService svc;
    DlnaAction act;
    TEST_ASSERT_FALSE(dlnaSoapActionParse(NULL, &svc, &act));
    TEST_ASSERT_FALSE(dlnaSoapActionParse("urn:schemas-upnp-org:service:AVTransport:1", &svc, &act)); /* 缺# */
    TEST_ASSERT_FALSE(dlnaSoapActionParse("urn:schemas-upnp-org:service:AVTransport:1#Nonsense", &svc, &act));
    TEST_ASSERT_FALSE(dlnaSoapActionParse("urn:schemas-upnp-org:service:BadRequest:1#Play", &svc, &act));
    TEST_ASSERT_FALSE(dlnaSoapActionParse("urn:schemas-upnp-org:service:AVTransport:2#Play", &svc, &act)); /* 版本不符 */
}

void test_service_type_roundtrip(void)
{
    TEST_ASSERT_EQUAL_STRING("urn:schemas-upnp-org:service:AVTransport:1",
                             dlnaServiceType(DLNA_SVC_AVTRANSPORT));
    TEST_ASSERT_EQUAL_STRING("urn:schemas-upnp-org:service:RenderingControl:1",
                             dlnaServiceType(DLNA_SVC_RENDERING_CONTROL));
    TEST_ASSERT_NULL(dlnaServiceType(DLNA_SVC_NONE));
}

/* ===== DMR 状态机（方案 §8-D5） ===== */
void test_dmr_no_media_play_rejected(void)
{
    DmrState st = {DMR_NO_MEDIA_PRESENT, DMR_STATUS_OK};
    int err = 0;
    TEST_ASSERT_FALSE(dlnaDmrApply(&st, DLNA_A_PLAY, &err));
    TEST_ASSERT_EQUAL_INT(DLNA_ERR_TRANSITION, err);
    TEST_ASSERT_FALSE(dlnaDmrApply(&st, DLNA_A_PAUSE, &err));
    TEST_ASSERT_EQUAL_INT(DLNA_ERR_TRANSITION, err);
    /* STOP：no-op 成功 */
    TEST_ASSERT_TRUE(dlnaDmrApply(&st, DLNA_A_STOP, &err));
    TEST_ASSERT_EQUAL_UINT8(DMR_NO_MEDIA_PRESENT, st.transport);
}

void test_dmr_seturi_then_play(void)
{
    DmrState st = {DMR_NO_MEDIA_PRESENT, DMR_STATUS_OK};
    int err = 0;
    TEST_ASSERT_TRUE(dlnaDmrApply(&st, DLNA_A_SET_URI, &err));
    TEST_ASSERT_EQUAL_UINT8(DMR_STOPPED, st.transport);
    TEST_ASSERT_TRUE(dlnaDmrApply(&st, DLNA_A_PLAY, &err));
    TEST_ASSERT_EQUAL_UINT8(DMR_PLAYING, st.transport);
}

void test_dmr_playing_transitions(void)
{
    DmrState st = {DMR_PLAYING, DMR_STATUS_OK};
    int err = 0;
    /* PLAYING 中再 Play：no-op 不反转（P1-4 幂等） */
    TEST_ASSERT_TRUE(dlnaDmrApply(&st, DLNA_A_PLAY, &err));
    TEST_ASSERT_EQUAL_UINT8(DMR_PLAYING, st.transport);
    TEST_ASSERT_TRUE(dlnaDmrApply(&st, DLNA_A_PAUSE, &err));
    TEST_ASSERT_EQUAL_UINT8(DMR_PAUSED_PLAYBACK, st.transport);
    /* PAUSED 中再 Pause：no-op 不反转 */
    TEST_ASSERT_TRUE(dlnaDmrApply(&st, DLNA_A_PAUSE, &err));
    TEST_ASSERT_EQUAL_UINT8(DMR_PAUSED_PLAYBACK, st.transport);
    TEST_ASSERT_TRUE(dlnaDmrApply(&st, DLNA_A_PLAY, &err));
    TEST_ASSERT_EQUAL_UINT8(DMR_PLAYING, st.transport);
}

void test_dmr_stop_and_repush(void)
{
    DmrState st = {DMR_PLAYING, DMR_STATUS_OK};
    int err = 0;
    TEST_ASSERT_TRUE(dlnaDmrApply(&st, DLNA_A_STOP, &err));
    TEST_ASSERT_EQUAL_UINT8(DMR_STOPPED, st.transport);
    /* STOPPED 中 Pause 拒绝（网收 STOP 后是关流语义，非暂停） */
    TEST_ASSERT_FALSE(dlnaDmrApply(&st, DLNA_A_PAUSE, &err));
    /* 重推 = SET_URI + PLAY */
    TEST_ASSERT_TRUE(dlnaDmrApply(&st, DLNA_A_SET_URI, &err));
    TEST_ASSERT_TRUE(dlnaDmrApply(&st, DLNA_A_PLAY, &err));
    TEST_ASSERT_EQUAL_UINT8(DMR_PLAYING, st.transport);
}

void test_dmr_seturi_resets_error(void)
{
    DmrState st = {DMR_STOPPED, DMR_STATUS_ERROR};
    int err = 0;
    TEST_ASSERT_TRUE(dlnaDmrApply(&st, DLNA_A_SET_URI, &err));
    TEST_ASSERT_EQUAL_UINT8(DMR_STATUS_OK, st.status);
}

void test_dmr_transport_strings(void)
{
    TEST_ASSERT_EQUAL_STRING("NO_MEDIA_PRESENT", dlnaTransportStr(DMR_NO_MEDIA_PRESENT));
    TEST_ASSERT_EQUAL_STRING("STOPPED", dlnaTransportStr(DMR_STOPPED));
    TEST_ASSERT_EQUAL_STRING("PLAYING", dlnaTransportStr(DMR_PLAYING));
    TEST_ASSERT_EQUAL_STRING("PAUSED_PLAYBACK", dlnaTransportStr(DMR_PAUSED_PLAYBACK));
    TEST_ASSERT_EQUAL_STRING("OK", dlnaStatusStr(DMR_STATUS_OK));
    TEST_ASSERT_EQUAL_STRING("ERROR_OCCURRED", dlnaStatusStr(DMR_STATUS_ERROR));
}

/* ===== XML 提取与转义 ===== */
void test_xml_find_tag_basic_and_attrs(void)
{
    char out[128];
    TEST_ASSERT_TRUE(dlnaXmlFindTag(
        "<s:Body><u:Play xmlns:u=\"urn:x\"><InstanceID>0</InstanceID><Speed>1</Speed></u:Play></s:Body>",
        "InstanceID", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("0", out);
    TEST_ASSERT_TRUE(dlnaXmlFindTag(
        "<CurrentURI>http://192.168.1.8:8080/music/a.mp3</CurrentURI>", "CurrentURI", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("http://192.168.1.8:8080/music/a.mp3", out);
    /* 属性容错 + 首尾空白剥离 */
    TEST_ASSERT_TRUE(dlnaXmlFindTag(
        "<CurrentURIMetaData val=\"x\">  dc:title </CurrentURIMetaData>", "CurrentURIMetaData", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("dc:title", out);
    TEST_ASSERT_FALSE(dlnaXmlFindTag("<Other>x</Other>", "CurrentURI", out, sizeof(out)));
}

void test_xml_find_tag_no_substring_false_hit(void)
{
    char out[64];
    /* CurrentURI 是 CurrentURIMetaData 的前缀：只有后缀不完整时不得命中 */
    TEST_ASSERT_FALSE(dlnaXmlFindTag(
        "<CurrentURIMetaData>bad</CurrentURIMetaData>", "CurrentURI", out, sizeof(out)));
    /* 真标签在长子串之后仍能找到 */
    TEST_ASSERT_TRUE(dlnaXmlFindTag(
        "<CurrentURIMetaData>x</CurrentURIMetaData><CurrentURI>real</CurrentURI>",
        "CurrentURI", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("real", out);
}

void test_xml_escape_unescape(void)
{
    char out[128];
    /* a < b & c " d ' e → 1+4+1+5+1+6+1+6+1 = 26 */
    TEST_ASSERT_EQUAL_INT(26, (int)dlnaXmlEscape("a<b&c\"d'e", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("a&lt;b&amp;c&quot;d&apos;e", out);
    char back[64];
    dlnaXmlUnescape("a&lt;b&amp;c&quot;d&apos;e", back, sizeof(back));
    TEST_ASSERT_EQUAL_STRING("a<b&c\"d'e", back);
    /* 截断安全：cap 小不越界 */
    char tiny[4];
    dlnaXmlEscape("<>&", tiny, sizeof(tiny));
    TEST_ASSERT_EQUAL_STRING("&lt", tiny); /* 3B 容量截断后 NUL 收尾 */
}

/* ===== URI 与标题 ===== */
void test_uri_gate(void)
{
    TEST_ASSERT_TRUE(dlnaUriOk("http://192.168.1.8:8080/a.mp3"));
    TEST_ASSERT_TRUE(dlnaUriOk("https://example.com/a.mp3")); /* 2.23.142 D4 v2 放开 */
    TEST_ASSERT_FALSE(dlnaUriOk("ftp://x/y"));
    TEST_ASSERT_FALSE(dlnaUriOk("http://"));
    TEST_ASSERT_FALSE(dlnaUriOk(NULL));
    char longUri[600];
    memset(longUri, 'a', sizeof(longUri));
    longUri[0] = 'h'; /* 伪 http 前缀 + 超长 */
    memcpy(longUri, "http://", 7);
    longUri[sizeof(longUri) - 1] = 0;
    TEST_ASSERT_FALSE(dlnaUriOk(longUri));
}

void test_title_from_uri(void)
{
    char out[64];
    dlnaTitleFromUri("http://192.168.1.8:8080/music/%E6%AD%8C.mp3?token=abc", out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("%E6%AD%8C.mp3", out);
    dlnaTitleFromUri("http://h/track01.flac", out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("track01.flac", out);
    dlnaTitleFromUri("http://h/", out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("h", out);
}

/* ===== 数值映射 ===== */
void test_volume_mapping(void)
{
    TEST_ASSERT_EQUAL_INT(0, dlnaVolTo31(0));
    TEST_ASSERT_EQUAL_INT(31, dlnaVolTo31(100));
    TEST_ASSERT_EQUAL_INT(15, dlnaVolTo31(50));
    TEST_ASSERT_EQUAL_INT(0, dlnaVolTo31(-5));
    TEST_ASSERT_EQUAL_INT(31, dlnaVolTo31(150));
    TEST_ASSERT_EQUAL_INT(100, dlnaVolTo100(31));
    TEST_ASSERT_EQUAL_INT(0, dlnaVolTo100(0));
    TEST_ASSERT_EQUAL_INT(51, dlnaVolTo100(16)); /* 1600/31 整除截断 */
    TEST_ASSERT_EQUAL_INT(0, dlnaVolTo100(-1));
    TEST_ASSERT_EQUAL_INT(100, dlnaVolTo100(99)); /* clamp */
}

void test_reltime_format(void)
{
    char out[24];
    dlnaFormatRelTime(0, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("0:00:00", out);
    dlnaFormatRelTime(245, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("0:04:05", out);
    dlnaFormatRelTime(3661, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("1:01:01", out);
    dlnaFormatRelTime(-3, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("0:00:00", out);
}

void test_udn_from_mac(void)
{
    uint8_t mac[6] = {0xA0, 0xB1, 0xC2, 0xD3, 0xE4, 0xF5};
    char out[48];
    dlnaUdnFromMac(mac, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("uuid:94732f4d-a04d-4000-8000-a0b1c2d3e4f5", out);
    dlnaUdnFromMac(NULL, out, sizeof(out));
    TEST_ASSERT_TRUE(strstr(out, "000000000000") != NULL);
}

/* ===== SSDP ===== */
void test_ssdp_match(void)
{
    TEST_ASSERT_TRUE(dlnaSsdpWantsAll("ssdp:all"));
    TEST_ASSERT_FALSE(dlnaSsdpWantsAll("ssdp:discover"));
    TEST_ASSERT_TRUE(dlnaSsdpStEq("upnp:rootdevice", "upnp:rootdevice"));
    TEST_ASSERT_TRUE(dlnaSsdpStEq(
        "urn:schemas-upnp-org:device:MediaRenderer:1", "urn:schemas-upnp-org:device:MediaRenderer:1"));
    TEST_ASSERT_FALSE(dlnaSsdpStEq("upnp:rootdevice", "uuid:x"));
    TEST_ASSERT_FALSE(dlnaSsdpStEq(NULL, "upnp:rootdevice"));
}

void test_ssdp_reply_shape(void)
{
    char buf[512];
    size_t n = dlnaSsdpReply("upnp:rootdevice", "uuid:abc", "http://192.168.1.2:49152/description.xml",
                             buf, sizeof(buf));
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_TRUE(strstr(buf, "HTTP/1.1 200 OK\r\n") == buf);
    TEST_ASSERT_TRUE(strstr(buf, "CACHE-CONTROL: max-age=1800\r\n") != NULL);
    TEST_ASSERT_TRUE(strstr(buf, "EXT:\r\n") != NULL);
    TEST_ASSERT_TRUE(strstr(buf, "ST: upnp:rootdevice\r\n") != NULL);
    TEST_ASSERT_TRUE(strstr(buf, "USN: uuid:abc\r\n") != NULL);
    TEST_ASSERT_TRUE(strstr(buf, "\r\n\r\n") != NULL);
    /* 容量不足返回 0 */
    char tiny[32];
    TEST_ASSERT_EQUAL_INT(0, (int)dlnaSsdpReply("upnp:rootdevice", "u", "http://x/d.xml", tiny, sizeof(tiny)));
}

void test_ssdp_notify_shape(void)
{
    char buf[512];
    size_t n = dlnaSsdpNotify(true, "upnp:rootdevice", "uuid:abc",
                              "http://192.168.1.2:49152/description.xml", buf, sizeof(buf));
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_TRUE(strstr(buf, "NOTIFY * HTTP/1.1\r\n") == buf);
    TEST_ASSERT_TRUE(strstr(buf, "HOST: 239.255.255.250:1900\r\n") != NULL);
    TEST_ASSERT_TRUE(strstr(buf, "NTS: ssdp:alive\r\n") != NULL);
    n = dlnaSsdpNotify(false, "upnp:rootdevice", "uuid:abc", "http://x/d.xml", buf, sizeof(buf));
    TEST_ASSERT_TRUE(strstr(buf, "NTS: ssdp:byebye\r\n") != NULL);
}

/* ===== SOAP 响应形状（互审 P2-4） ===== */
void test_soap_response_envelope(void)
{
    char buf[1024];
    size_t n = dlnaSoapResponse(DLNA_SVC_AVTRANSPORT, "Play",
                                "<TransactionID>0</TransactionID>", buf, sizeof(buf));
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_TRUE(strstr(buf,
                            "<u:PlayResponse xmlns:u=\"urn:schemas-upnp-org:service:AVTransport:1\">") != NULL);
    TEST_ASSERT_TRUE(strstr(buf, "</u:PlayResponse>") != NULL);
    /* 无出参动作也要空响应元素（Stop） */
    n = dlnaSoapResponse(DLNA_SVC_AVTRANSPORT, "Stop", NULL, buf, sizeof(buf));
    TEST_ASSERT_TRUE(strstr(buf, "<u:StopResponse xmlns:u=") != NULL);
    TEST_ASSERT_TRUE(strstr(buf, "</u:StopResponse></s:Body>") != NULL);
}

void test_soap_fault_shape(void)
{
    char buf[1024];
    size_t n = dlnaSoapFault(DLNA_ERR_ILLEGAL_URI, "Unsupported URI scheme", buf, sizeof(buf));
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_TRUE(strstr(buf, "<errorCode>714</errorCode>") != NULL);
    TEST_ASSERT_TRUE(strstr(buf, "<errorDescription>Unsupported URI scheme</errorDescription>") != NULL);
    TEST_ASSERT_TRUE(strstr(buf, "urn:schemas-upnp-org:control-1-0") != NULL);
}

/* ===== 安全拼接 ===== */
void test_append_truncation(void)
{
    char buf[8];
    buf[0] = 0;
    size_t o = dlnaAppend(buf, sizeof(buf), 0, "1234567890");
    TEST_ASSERT_EQUAL_INT(7, (int)o);
    TEST_ASSERT_EQUAL_STRING("1234567", buf);
    /* 满后再拼不变 */
    o = dlnaAppend(buf, sizeof(buf), o, "XYZ");
    TEST_ASSERT_EQUAL_INT(7, (int)o);
}

/* ===== 播完等价判定（2026-10-25 连播修复；真机 dlna_autoplay T1-T4 定案）===== */
void test_ended_as_eof(void)
{
    /* libEof 直通（原语义不变） */
    TEST_ASSERT_TRUE(dlnaEndedAsEof(true, 0, 0, 0));
    /* T3 形态：CL 直链 60s 播完被 decode-fail 探针杀（reason=4），库测时长 60 */
    TEST_ASSERT_TRUE(dlnaEndedAsEof(false, 60, 60, 60));
    /* T4 形态：chunked 库测时长 0、DIDL 声明 60 是唯一源；播完读数 62（插值超程） */
    TEST_ASSERT_TRUE(dlnaEndedAsEof(false, 60, 0, 62));
    /* 尾沿 margin 3s：dur-3 恰命中 */
    TEST_ASSERT_TRUE(dlnaEndedAsEof(false, 0, 100, 97));
    TEST_ASSERT_FALSE(dlnaEndedAsEof(false, 0, 100, 96));
    /* 中途断网（真 STALL）：远未播到尾沿——不误判，回落 ERROR 原语义 */
    TEST_ASSERT_FALSE(dlnaEndedAsEof(false, 0, 100, 40));
    TEST_ASSERT_FALSE(dlnaEndedAsEof(false, 300, 0, 40));
    /* 双时长源取大：DIDL 低报 30 但库测 100（播 40s）不判完；反之库测 0/DIDL 100 同 */
    TEST_ASSERT_FALSE(dlnaEndedAsEof(false, 30, 100, 35));
    TEST_ASSERT_TRUE(dlnaEndedAsEof(false, 30, 100, 97));
    TEST_ASSERT_TRUE(dlnaEndedAsEof(false, 100, 0, 97));
    /* 短值/零时长（直播流）：不判（dur>=5 门） */
    TEST_ASSERT_FALSE(dlnaEndedAsEof(false, 0, 0, 999));
    TEST_ASSERT_FALSE(dlnaEndedAsEof(false, 4, 0, 4));
    TEST_ASSERT_TRUE(dlnaEndedAsEof(false, 5, 0, 2)); /* dur=5 恰过门且 pos+3>=dur */
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_soapaction_parse_ok);
    RUN_TEST(test_soapaction_parse_quoted);
    RUN_TEST(test_header_find_endtoend);
    RUN_TEST(test_gena_lastchange);
    RUN_TEST(test_soapaction_parse_rejects);
    RUN_TEST(test_service_type_roundtrip);
    RUN_TEST(test_dmr_no_media_play_rejected);
    RUN_TEST(test_dmr_seturi_then_play);
    RUN_TEST(test_dmr_playing_transitions);
    RUN_TEST(test_dmr_stop_and_repush);
    RUN_TEST(test_dmr_seturi_resets_error);
    RUN_TEST(test_dmr_transport_strings);
    RUN_TEST(test_xml_find_tag_basic_and_attrs);
    RUN_TEST(test_xml_find_tag_no_substring_false_hit);
    RUN_TEST(test_xml_escape_unescape);
    RUN_TEST(test_uri_gate);
    RUN_TEST(test_title_from_uri);
    RUN_TEST(test_volume_mapping);
    RUN_TEST(test_reltime_format);
    RUN_TEST(test_udn_from_mac);
    RUN_TEST(test_ssdp_match);
    RUN_TEST(test_ssdp_reply_shape);
    RUN_TEST(test_ssdp_notify_shape);
    RUN_TEST(test_soap_response_envelope);
    RUN_TEST(test_soap_fault_shape);
    RUN_TEST(test_append_truncation);
    RUN_TEST(test_soapaction_seek_setnext);
    RUN_TEST(test_seek_gate);
    RUN_TEST(test_didl_parse_escaped);
    RUN_TEST(test_scpd_ref_shape);
    RUN_TEST(test_ended_as_eof);
    return UNITY_END();
}
