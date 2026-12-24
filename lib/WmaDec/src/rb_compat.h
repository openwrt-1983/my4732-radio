/*
 * rb_compat.h — Rockbox codec 环境等价 shim（lib/WmaDec 移植专用）
 *
 * 背景：Rockbox libwma（wmadeci.c 等）依赖 codec 环境（codecs.h/codeclib.h/
 * libasf/asf.h）与 IRAM 段属性宏。本头以最小等价物承接，全部改造点登记在
 * lib/WmaDec/PATCHES.md。
 *
 * 许可说明：本 shim 为新写代码（av_log2 简化实现 + 宏替换）；vendor 源文件的
 * 原始许可（LGPL/GPL）保留于各文件头。
 */
#ifndef WMADEC_RB_COMPAT_H
#define WMADEC_RB_COMPAT_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <inttypes.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- fixed32 定点类型（前置：ff_imdct_calc 声明等后续条目依赖；原 types.h 内容） ---- */
#ifndef WMADEC_TYPES_H
#define WMADEC_TYPES_H
#define fixed32 int32_t
#define fixed64 int64_t
#endif

/* ---- Rockbox 段属性宏 → 空（真机大缓冲改走 wma_mem arena，见 wmadeci.c 改造） ---- */
#define IBSS_ATTR
#define ICONST_ATTR
#define ICONST_ATTR_WMA_XL_IRAM
#define ICODE_ATTR
#define IBSS_ATTR_WMA_LARGE_IRAM
#define IBSS_ATTR_WMA_XL_IRAM
#define MEM_ALIGN_ATTR __attribute__((aligned(4)))
#define INLINE_ATTR inline

/* ---- ff_imdct_calc 声明（原经 codeclib.h 链式可见；mdct.c 提供定义） ---- */
void ff_imdct_calc(unsigned int nbits, fixed32 *output, const fixed32 *input);

/* ---- 日志宏：音频路径强制静默（方案 §3.1-xi：每行 ~5ms 阻塞写禁入解码循环） ---- */
#ifndef WMADEC_LOG_ENABLE
#define DEBUGF(...) do {} while (0)
#define LOGF(...)   do {} while (0)
#else
#include <stdio.h>
#define DEBUGF(...) do { fprintf(stderr, __VA_ARGS__); } while (0)
#define LOGF(...)   do { fprintf(stderr, __VA_ARGS__); } while (0)
#endif

/* ---- fixed32 定点类型（原 types.h 内容并入；显式 int32_t/int64_t，MinGW long=32 已踩坑） ---- */
/* v3.0：定义已前置（见文件顶部），此处保留空洞注释避免二段定义 */

/* ---- av_log2（codeclib.h bs_generic 的独立简化实现；软件 log2） ---- */
static INLINE_ATTR unsigned int av_log2(unsigned int v)
{
    unsigned int r = 0;
    while ((v >>= 1) != 0)
        r++;
    return r;
}

/* ---- 字节交换（原 platform.h 提供给 ffmpeg_get_bits 的内联；小端目标恒空转） ---- */
#ifndef SWAP16_DEFINED
#define SWAP16_DEFINED
static INLINE_ATTR uint16_t swap16(uint16_t v) { return (uint16_t)(((v << 8) | (v >> 8)) & 0xffffu); }
static INLINE_ATTR uint32_t swap32(uint32_t v)
{
    return ((v & 0xffu) << 24) | ((v & 0xff00u) << 8) | ((v >> 8) & 0xff00u) | ((v >> 24) & 0xffu);
}
#endif

/* ---- asf_waveformatex_t 等价结构（照抄 Rockbox libasf/asf.h 字段序） ---- */
struct asf_waveformatex_s {
    uint32_t packet_size;
    int audiostream;
    uint16_t codec_id;
    uint16_t channels;
    uint32_t rate;
    uint32_t bitrate;
    uint16_t blockalign;
    uint16_t bitspersample;
    uint16_t datalen;
    uint64_t numpackets;
    uint8_t data[46];
};
typedef struct asf_waveformatex_s asf_waveformatex_t;

/* ---- ASF 错误码（Rockbox libasf/asf.h） ---- */
enum {
    ASF_ERROR_INTERNAL       = -1,  /* API 入参错误 */
    ASF_ERROR_OUTOFMEM       = -2,  /* 内部分配失败 */
    ASF_ERROR_EOF            = -3,  /* 意外文件尾 */
    ASF_ERROR_IO             = -4,  /* 读写出错 */
    ASF_ERROR_INVALID_LENGTH = -5,  /* 长度字段冲突 */
    ASF_ERROR_INVALID_VALUE  = -6,  /* 其他取值冲突 */
    ASF_ERROR_INVALID_OBJECT = -7,  /* ASF 对象缺失/错位 */
    ASF_ERROR_OBJECT_SIZE    = -8,  /* 对象尺寸过小 */
    ASF_ERROR_SEEKABLE       = -9,  /* 文件不可 seek */
    ASF_ERROR_SEEK           = -10, /* seek 失败 */
    ASF_ERROR_ENCRYPTED      = -11  /* 文件加密 */
};

/* ---- codec id（Rockbox libasf/asf.h） ---- */
#define ASF_CODEC_ID_WMAV1      0x160
#define ASF_CODEC_ID_WMAV2      0x161
#define ASF_CODEC_ID_WMAPRO     0x162
#define ASF_CODEC_ID_WMAVOICE   0x00A
#define ASF_CODEC_ID_MP3        0x055

/* ---- codeclib_misc.h 的 magic union 依赖（目标恒小端：x86 native/ESP32） ---- */
/* v3.5 根修（2026-10-30）：**绝不能定义 ROCKBOX_BIG_ENDIAN**。vendor 代码一律写
 * `#ifdef ROCKBOX_BIG_ENDIAN`（只判有无、不判值），原写法 `#define ... 0` 在小端机器上
 * 依然会走进大端分支：IntTo64/fixtoi64 字节序反转 → wma_decode_init 里
 * bps=bit_rate/(ch*rate) 算出垃圾值 → 44.1k/128kbps 被误判成低码率 →
 * use_noise_coding 该关却开着 → 每帧按不存在的噪声编码位解析 → 位流全程错位 →
 * 输出是噪声而不是音乐（ffmpeg 参考解码同文件为正常音调，native 与真机同症状）。 */
#ifndef ROCKBOX_LITTLE_ENDIAN
#define ROCKBOX_LITTLE_ENDIAN 1
#endif
#ifdef ROCKBOX_BIG_ENDIAN
#undef ROCKBOX_BIG_ENDIAN
#endif

/* ---- 分支预测提示（原 platform.h 链提供；fft-ffmpeg.c 使用） ---- */
#ifndef LIKELY
#define LIKELY(x)   (__builtin_expect(!!(x), 1))
#define UNLIKELY(x) (__builtin_expect(!!(x), 0))
#endif

/* ---- WMA 解码核心接口由 vendor/wmadec.h 声明（WMADecodeContext 定义所在） ---- */

#ifdef __cplusplus
}
#endif

#endif /* WMADEC_RB_COMPAT_H */
