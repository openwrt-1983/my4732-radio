/**
 * @file dlna_xml.c
 * @brief 描述文档/SCPD 模板实现（静态拼装；动态文本一律过 dlnaXmlEscape）
 */
#include "dlna_xml.h"
#include "../DlnaLogic.h"

#include <stdio.h>
#include <string.h>

size_t dlnaXmlDescription(const char *friendlyName, const char *udn,
                          const char *locationBase, char *out, size_t cap)
{
    if (!out || cap == 0 || !friendlyName || !udn || !locationBase)
        return 0;
    char escName[128];
    dlnaXmlEscape(friendlyName, escName, sizeof(escName));
    int n = snprintf(out, cap,
                     "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                     "<root xmlns=\"urn:schemas-upnp-org:device-1-0\" "
                     "xmlns:dlna=\"urn:schemas-dlna-org:device-1-0\">"
                     "<specVersion><major>1</major><minor>0</minor></specVersion>"
                     "<device>"
                     "<deviceType>urn:schemas-upnp-org:device:MediaRenderer:1</deviceType>"
                     "<friendlyName>%s</friendlyName>"
                     "<manufacturer>My4732Radio</manufacturer>"
                     "<manufacturerURL>http://localhost/</manufacturerURL>"
                     "<modelDescription>SI4732 Radio with DLNA</modelDescription>"
                     "<modelName>My4732Radio</modelName>"
                     "<modelNumber>2.23</modelNumber>"
                     "<UDN>%s</UDN>"
                     "<dlna:X_DLNADOC xmlns:dlna=\"urn:schemas-dlna-org:device-1-0\">DMR-1.50</dlna:X_DLNADOC>"
                     "<serviceList>"
                     "<service>"
                     "<serviceType>urn:schemas-upnp-org:service:AVTransport:1</serviceType>"
                     "<serviceId>urn:upnp-org:serviceId:AVTransport</serviceId>"
                     "<SCPDURL>/scpd_avtransport.xml</SCPDURL>"
                     "<controlURL>/ctrl/AVTransport</controlURL>"
                     "<eventSubURL>/evt/AVTransport</eventSubURL>"
                     "</service>"
                     "<service>"
                     "<serviceType>urn:schemas-upnp-org:service:RenderingControl:1</serviceType>"
                     "<serviceId>urn:upnp-org:serviceId:RenderingControl</serviceId>"
                     "<SCPDURL>/scpd_rendering.xml</SCPDURL>"
                     "<controlURL>/ctrl/RenderingControl</controlURL>"
                     "<eventSubURL>/evt/RenderingControl</eventSubURL>"
                     "</service>"
                     "<service>"
                     "<serviceType>urn:schemas-upnp-org:service:ConnectionManager:1</serviceType>"
                     "<serviceId>urn:upnp-org:serviceId:ConnectionManager</serviceId>"
                     "<SCPDURL>/scpd_cm.xml</SCPDURL>"
                     "<controlURL>/ctrl/ConnectionManager</controlURL>"
                     "<eventSubURL>/evt/ConnectionManager</eventSubURL>"
                     "</service>"
                     "</serviceList>"
                     "</device>"
                     "<URLBase>%s</URLBase>"
                     "</root>",
                     escName, udn, locationBase);
    if (n < 0 || (size_t)n >= cap)
        return 0;
    return (size_t)n;
}

/* §7.9 刀D4（互审 P0-3/P1-10）：SCPD 升级为全参数静态常量（flash，经 resp->bodyRef
 * 零拷贝直发）——原动态精简版（动作只带 InstanceID 入参）与 SOAP 响应出参不一致，
 * Cling 系严格控制点（UAPP/Audirvana）按 SCPD 逐参校验会静默丢弃整个响应；全参数
 * 版体积 4~6K 超出 DLNA_RESP_MAX=3072，静态化为唯一可行路径。动作出入参与
 * Dlna.cpp handleSoap 的响应严格一一对应（响应多/少一个参数都会被严格端丢弃）：
 * GetPositionInfo 8 出参（AbsTime=NOT_IMPLEMENTED/RelCount/AbsCount=2147483647）、
 * GetMediaInfo 9 出参（MediaDuration 标准名，弃用非标的 TrackDuration 出参名）、
 * Seek 3 入参（InstanceID/Unit/Target）、SetNext 3 入参；未实现动作
 * （GetCurrentConnectionIDs/Info、GetMute 等）从声明中移除（声明了不实现=严格端
 * 调用即 402，等同自曝；移除后控制点不显示对应按钮） */
static const char k_scpdAvt[] =
    "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
    "<scpd xmlns=\"urn:schemas-upnp-org:service-1-0\">"
    "<specVersion><major>1</major><minor>0</minor></specVersion>"
    "<actionList>"
    "<action><name>SetAVTransportURI</name><argumentList>"
    "<argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
    "<argument><name>CurrentURI</name><direction>in</direction><relatedStateVariable>AVTransportURI</relatedStateVariable></argument>"
    "<argument><name>CurrentURIMetaData</name><direction>in</direction><relatedStateVariable>AVTransportURIMetaData</relatedStateVariable></argument>"
    "</argumentList></action>"
    "<action><name>SetNextAVTransportURI</name><argumentList>"
    "<argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
    "<argument><name>NextURI</name><direction>in</direction><relatedStateVariable>NextAVTransportURI</relatedStateVariable></argument>"
    "<argument><name>NextURIMetaData</name><direction>in</direction><relatedStateVariable>NextAVTransportURIMetaData</relatedStateVariable></argument>"
    "</argumentList></action>"
    "<action><name>Play</name><argumentList>"
    "<argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
    "<argument><name>Speed</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_Speed</relatedStateVariable></argument>"
    "</argumentList></action>"
    "<action><name>Pause</name><argumentList>"
    "<argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
    "</argumentList></action>"
    "<action><name>Stop</name><argumentList>"
    "<argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
    "</argumentList></action>"
    "<action><name>Seek</name><argumentList>"
    "<argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
    "<argument><name>Unit</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_SeekMode</relatedStateVariable></argument>"
    "<argument><name>Target</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_SeekTarget</relatedStateVariable></argument>"
    "</argumentList></action>"
    "<action><name>GetTransportInfo</name><argumentList>"
    "<argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
    "<argument><name>CurrentTransportState</name><direction>out</direction><relatedStateVariable>TransportState</relatedStateVariable></argument>"
    "<argument><name>CurrentTransportStatus</name><direction>out</direction><relatedStateVariable>TransportStatus</relatedStateVariable></argument>"
    "<argument><name>CurrentSpeed</name><direction>out</direction><relatedStateVariable>A_ARG_TYPE_Speed</relatedStateVariable></argument>"
    "</argumentList></action>"
    "<action><name>GetPositionInfo</name><argumentList>"
    "<argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
    "<argument><name>Track</name><direction>out</direction><relatedStateVariable>CurrentTrack</relatedStateVariable></argument>"
    "<argument><name>TrackDuration</name><direction>out</direction><relatedStateVariable>CurrentTrackDuration</relatedStateVariable></argument>"
    "<argument><name>TrackMetaData</name><direction>out</direction><relatedStateVariable>CurrentTrackMetaData</relatedStateVariable></argument>"
    "<argument><name>TrackURI</name><direction>out</direction><relatedStateVariable>CurrentTrackURI</relatedStateVariable></argument>"
    "<argument><name>RelTime</name><direction>out</direction><relatedStateVariable>RelativeTimePosition</relatedStateVariable></argument>"
    "<argument><name>AbsTime</name><direction>out</direction><relatedStateVariable>AbsoluteTimePosition</relatedStateVariable></argument>"
    "<argument><name>RelCount</name><direction>out</direction><relatedStateVariable>RelativeCounterPosition</relatedStateVariable></argument>"
    "<argument><name>AbsCount</name><direction>out</direction><relatedStateVariable>AbsoluteCounterPosition</relatedStateVariable></argument>"
    "</argumentList></action>"
    "<action><name>GetMediaInfo</name><argumentList>"
    "<argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
    "<argument><name>NrTracks</name><direction>out</direction><relatedStateVariable>NumberOfTracks</relatedStateVariable></argument>"
    "<argument><name>MediaDuration</name><direction>out</direction><relatedStateVariable>CurrentMediaDuration</relatedStateVariable></argument>"
    "<argument><name>CurrentURI</name><direction>out</direction><relatedStateVariable>AVTransportURI</relatedStateVariable></argument>"
    "<argument><name>CurrentURIMetaData</name><direction>out</direction><relatedStateVariable>AVTransportURIMetaData</relatedStateVariable></argument>"
    "<argument><name>NextURI</name><direction>out</direction><relatedStateVariable>NextAVTransportURI</relatedStateVariable></argument>"
    "<argument><name>NextURIMetaData</name><direction>out</direction><relatedStateVariable>NextAVTransportURIMetaData</relatedStateVariable></argument>"
    "<argument><name>PlayMedium</name><direction>out</direction><relatedStateVariable>PlaybackStorageMedium</relatedStateVariable></argument>"
    "<argument><name>RecordMedium</name><direction>out</direction><relatedStateVariable>RecordStorageMedium</relatedStateVariable></argument>"
    "<argument><name>WriteStatus</name><direction>out</direction><relatedStateVariable>RecordMediumWriteStatus</relatedStateVariable></argument>"
    "</argumentList></action>"
    "</actionList>"
    "<serviceStateTable>"
    "<stateVariable sendEvents=\"yes\"><name>LastChange</name><dataType>string</dataType></stateVariable>"
    "<stateVariable sendEvents=\"yes\"><name>TransportState</name><dataType>string</dataType>"
    "<allowedValueList><allowedValue>STOPPED</allowedValue><allowedValue>PLAYING</allowedValue><allowedValue>PAUSED_PLAYBACK</allowedValue><allowedValue>TRANSITIONING</allowedValue><allowedValue>NO_MEDIA_PRESENT</allowedValue></allowedValueList></stateVariable>"
    "<stateVariable sendEvents=\"yes\"><name>TransportStatus</name><dataType>string</dataType></stateVariable>"
    "<stateVariable sendEvents=\"yes\"><name>CurrentTrackDuration</name><dataType>string</dataType></stateVariable>"
    "<stateVariable sendEvents=\"yes\"><name>AVTransportURI</name><dataType>string</dataType></stateVariable>"
    "<stateVariable sendEvents=\"yes\"><name>AVTransportURIMetaData</name><dataType>string</dataType></stateVariable>"
    "<stateVariable sendEvents=\"yes\"><name>CurrentTransportActions</name><dataType>string</dataType></stateVariable>" /* 码审 P2-14：事件里发的变量必须声明 */
    "<stateVariable sendEvents=\"yes\"><name>NextAVTransportURI</name><dataType>string</dataType></stateVariable>"
    "<stateVariable sendEvents=\"yes\"><name>NextAVTransportURIMetaData</name><dataType>string</dataType></stateVariable>"
    "<stateVariable sendEvents=\"no\"><name>NumberOfTracks</name><dataType>ui4</dataType></stateVariable>"
    "<stateVariable sendEvents=\"no\"><name>CurrentTrack</name><dataType>ui4</dataType></stateVariable>"
    "<stateVariable sendEvents=\"no\"><name>CurrentMediaDuration</name><dataType>string</dataType></stateVariable>"
    "<stateVariable sendEvents=\"no\"><name>CurrentTrackMetaData</name><dataType>string</dataType></stateVariable>"
    "<stateVariable sendEvents=\"no\"><name>CurrentTrackURI</name><dataType>string</dataType></stateVariable>"
    "<stateVariable sendEvents=\"no\"><name>RelativeTimePosition</name><dataType>string</dataType></stateVariable>"
    "<stateVariable sendEvents=\"no\"><name>AbsoluteTimePosition</name><dataType>string</dataType></stateVariable>"
    "<stateVariable sendEvents=\"no\"><name>RelativeCounterPosition</name><dataType>i4</dataType></stateVariable>"
    "<stateVariable sendEvents=\"no\"><name>AbsoluteCounterPosition</name><dataType>i4</dataType></stateVariable>"
    "<stateVariable sendEvents=\"no\"><name>PlaybackStorageMedium</name><dataType>string</dataType></stateVariable>"
    "<stateVariable sendEvents=\"no\"><name>RecordStorageMedium</name><dataType>string</dataType></stateVariable>"
    "<stateVariable sendEvents=\"no\"><name>RecordMediumWriteStatus</name><dataType>string</dataType></stateVariable>"
    "<stateVariable sendEvents=\"no\"><name>A_ARG_TYPE_InstanceID</name><dataType>ui4</dataType></stateVariable>"
    "<stateVariable sendEvents=\"no\"><name>A_ARG_TYPE_Speed</name><dataType>string</dataType></stateVariable>"
    "<stateVariable sendEvents=\"no\"><name>A_ARG_TYPE_SeekMode</name><dataType>string</dataType>"
    "<allowedValueList><allowedValue>REL_TIME</allowedValue></allowedValueList></stateVariable>"
    "<stateVariable sendEvents=\"no\"><name>A_ARG_TYPE_SeekTarget</name><dataType>string</dataType></stateVariable>"
    "</serviceStateTable></scpd>";

static const char k_scpdRc[] =
    "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
    "<scpd xmlns=\"urn:schemas-upnp-org:service-1-0\">"
    "<specVersion><major>1</major><minor>0</minor></specVersion>"
    "<actionList>"
    "<action><name>GetVolume</name><argumentList>"
    "<argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
    "<argument><name>Channel</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_Channel</relatedStateVariable></argument>"
    "<argument><name>CurrentVolume</name><direction>out</direction><relatedStateVariable>Volume</relatedStateVariable></argument>"
    "</argumentList></action>"
    "<action><name>SetVolume</name><argumentList>"
    "<argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
    "<argument><name>Channel</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_Channel</relatedStateVariable></argument>"
    "<argument><name>DesiredVolume</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_Volume</relatedStateVariable></argument>"
    "</argumentList></action>"
    "</actionList>"
    "<serviceStateTable>"
    "<stateVariable sendEvents=\"yes\"><name>LastChange</name><dataType>string</dataType></stateVariable>"
    "<stateVariable sendEvents=\"yes\"><name>Volume</name><dataType>ui2</dataType>"
    "<allowedValueRange><minimum>0</minimum><maximum>100</maximum><step>1</step></allowedValueRange></stateVariable>"
    "<stateVariable sendEvents=\"no\"><name>A_ARG_TYPE_InstanceID</name><dataType>ui4</dataType></stateVariable>"
    "<stateVariable sendEvents=\"no\"><name>A_ARG_TYPE_Channel</name><dataType>string</dataType>"
    "<allowedValueList><allowedValue>Master</allowedValue></allowedValueList></stateVariable>"
    "<stateVariable sendEvents=\"no\"><name>A_ARG_TYPE_Volume</name><dataType>ui2</dataType></stateVariable>"
    "</serviceStateTable></scpd>";

static const char k_scpdCm[] =
    "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
    "<scpd xmlns=\"urn:schemas-upnp-org:service-1-0\">"
    "<specVersion><major>1</major><minor>0</minor></specVersion>"
    "<actionList>"
    "<action><name>GetProtocolInfo</name><argumentList>"
    "<argument><name>InstanceID</name><direction>in</direction><relatedStateVariable>A_ARG_TYPE_InstanceID</relatedStateVariable></argument>"
    "<argument><name>Source</name><direction>out</direction><relatedStateVariable>SourceProtocolInfo</relatedStateVariable></argument>"
    "<argument><name>Sink</name><direction>out</direction><relatedStateVariable>SinkProtocolInfo</relatedStateVariable></argument>"
    "</argumentList></action>"
    "</actionList>"
    "<serviceStateTable>"
    "<stateVariable sendEvents=\"yes\"><name>SourceProtocolInfo</name><dataType>string</dataType></stateVariable>"
    "<stateVariable sendEvents=\"yes\"><name>SinkProtocolInfo</name><dataType>string</dataType></stateVariable>"
    "<stateVariable sendEvents=\"no\"><name>A_ARG_TYPE_InstanceID</name><dataType>ui4</dataType></stateVariable>"
    "</serviceStateTable></scpd>";

/* 静态 SCPD 直引（resp->bodyRef 用；svc 越界返回 NULL） */
const char *dlnaXmlScpdRef(int svc)
{
    switch (svc)
    {
    case 0: return k_scpdAvt;
    case 1: return k_scpdRc;
    case 2: return k_scpdCm;
    default: return NULL;
    }
}

/* 兼容包装（native 用例沿用动态形态；固件路径走 bodyRef 零拷贝） */
size_t dlnaXmlScpd(int svc, char *out, size_t cap)
{
    if (!out || cap == 0)
        return 0;
    const char *s = dlnaXmlScpdRef(svc);
    if (!s)
        return 0;
    size_t n = strlen(s);
    if (n >= cap)
    {
        out[0] = 0; /* 码审 P0-1 附：容量拒也清空 dest（防上层误用半初始化缓冲） */
        return 0;
    }
    memcpy(out, s, n + 1);
    return n;
}
