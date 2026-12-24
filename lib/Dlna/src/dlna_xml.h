/**
 * @file dlna_xml.h
 * @brief 描述文档/SCPD 静态模板（docs/DLNA音频渲染器方案.md §2.2/§5.5）
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 设备描述文档（root device MediaRenderer:1 + 3 服务 + X_DLNADOC DMR-1.50）。
 * friendlyName 内部已转义。返回长度，cap 不足返回 0。 */
size_t dlnaXmlDescription(const char *friendlyName, const char *udn,
                          const char *locationBase, char *out, size_t cap);

/* 精简 SCPD（控制点极少深校验；合法 XML + 动作名清单）。
 * svc: 0=AVTransport 1=RenderingControl 2=ConnectionManager */
size_t dlnaXmlScpd(int svc, char *out, size_t cap);

/* §7.9 刀D4：全参数静态 SCPD 直引（flash 常量；resp->bodyRef 零拷贝发送）。
 * svc: 0=AVTransport 1=RenderingControl 2=ConnectionManager；越界 NULL */
const char *dlnaXmlScpdRef(int svc);


#ifdef __cplusplus
}
#endif
