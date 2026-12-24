# WmaDec 移植补丁登记

- 立项：2026-10-30（docs/WebDAV订阅播放方案.md M1）
- 上游：Rockbox git master `lib/rbcodec/codecs/`（wmadeci.c=FFmpeg LGPL 血统；wmafixed/mdct_lookup/fixedpoint=GPLv2；快照基线 2026-10-30 拉取，留档 tools/_libwma_snapshot/）
- 铁律：`pio pkg update`/重装不影响本目录（vendor 内嵌，非 lib_deps）；重新拉上游须重放本登记全部改造

## 改造清单

### vendor/wmadeci.c（核心解码，46KB）
| # | 位置 | 改造 | 原因 |
|---|---|---|---|
| W1 | 头部 include | `<codecs.h>/<codecs/lib/codeclib.h>/<codecs/libasf/asf.h>` → `rb_compat.h` | codec 环境等价 shim |
| W2 | :36-67 static 数组区 | 全部 static 数组 → 指针 + `wma_statics_alloc()`（arena 切分，幂等） | 互审 P0-2：~105KB 默认落内部 BSS（sdkconfig 未开 SPIRAM_ALLOW_BSS），叠加现有 98KB 静态=复刻 v2.23.36 事故形态；改走 PSRAM arena |
| W3 | :1327 scratch_buf | 函数内 static 16KB → 文件级 `g_wma_scratch_buf`（arena） | 同 W2 |
| W4 | :498-512 noise 表 | `noisetable_exp` 引用 → `noise_rw`（arena 可写副本，init 时从 const 源 memcpy） | LSP/噪声模式 halve/double 归一化需可写；源表 const 进 flash（W5） |
| W5 | wma_decode_init 首行 | 插入 `wma_statics_alloc()` 调用 + 失败返 -1 | 会话期分配门 |

### vendor/wmadata.h（系数表）
| # | 位置 | 改造 | 原因 |
|---|---|---|---|
| D1 | :1583 noisetable_exp | 加 const | 源表进 flash；可写副本=W4 的 noise_rw（32KB 省内部 RAM） |

### vendor/wmadec.h
| # | 位置 | 改造 | 原因 |
|---|---|---|---|
| H1 | include | `<codecs/libasf/asf.h>` → `rb_compat.h` | asf_waveformatex_t 等价物 |
| H2 | 文件体 | extern "C" 包裹 | 被 C++（wma_api.cpp/WMADecoder）include |

### 其余 vendor 文件
| 文件 | 改造 |
|---|---|
| types.h | `<codecs/lib/codeclib.h>` → rb_compat.h（fixed32/fixed64 定义并入） |
| wmafixed.c | `<codecs.h>` → rb_compat.h；wmafixed.h extern "C" |
| mdct.c | codeclib.h/codeclib_misc.h → rb_compat.h（后者剔除，未实际引用） |
| mdct_lookup.c | `<codecs/lib/codeclib.h>` → rb_compat.h |
| ffmpeg_get_bits.h | `platform.h` → rb_compat.h；extern "C"（init_vlc_sparse 声明跨 C/C++） |
| fft-ffmpeg.c / ffmpeg_bitstream.c / fixedpoint.c | 无改动（自足；DEBUGF 已静默） |
| mdct.h/fft.h/mdct_lookup.h | extern "C"（mdct_lookup.h 无 include 行未包，仅被 .c 引用） |

### 新写文件（非 vendor）
| 文件 | 说明 |
|---|---|
| src/rb_compat.h | codec 环境 shim：段属性宏空、DEBUGF 静默、av_log2 独立实现（bs_generic 查表版未移植）、asf_waveformatex_t、ASF 错误码 |
| src/wma_mem.h/.cpp | PSRAM arena（192KB 单块 heap_caps_malloc SPIRAM；native 形态 WMADEC_NATIVE 走 malloc） |
| src/asf_stream.h/.c | push 版 ASF 解析状态机（header→data_hdr→packets；packet 层照 asf_read_packet 语义移植，I/O 层重写） |
| src/wma_api.h/.cpp | 对外胶水：feed→asf→superframe 分帧（blockalign 对齐，codec_wma.c:183-218 范式）→ fixed32 双通道→交织 int16（右移 13+饱和，native golden 校准项） |

## v3.0 调试期追加改造（2026-10-30 深夜战役，native 全绿后登记）

| # | 位置 | 改造 | 原因 |
|---|---|---|---|
| W6 | superframe_init else 分支 | init_get_bits(buf, buf_size*8) | **SEGV 根因**：Rockbox 无 reservoir 时不初始化 gb（buffer=NULL 悬挂），ffmpeg 原版 decode 前总是 init |
| W7 | GET_VLC 宏（get_bits.h） | 子表 index 防御（vlc-idx→wmaBitfault） | 子表索引飞取证 |
| W8 | UPDATE_CACHE（get_bits.h） | buffer NULL/越界防御（wmaBitfault） | 位流越界取证 |
| W9 | decode_exp_vlc/coef/hgain | 三处位流耗尽防御（-3/-9/-10） | 有声帧位流异常弃帧不崩 |
| W10 | HIGH_BAND_MAX_SIZE 16→25（wmadec.h） | **有声帧 SEGV 真凶**：192kbps 立体声高频带 >16，high_band_coded[16] 越界写踩 ctx | Rockbox 样本域偏窄 |
| W11 | get_vlc2 → wma_get_vlc2_safe（exp 表） | 显式三层查表+每层检查 | 宏隐蔽行为取证/防御 |
| W12 | wma_api f32_to_i16 移位 | >>13 → **>>18**（ffmpeg golden peak 8030 对照，>>13 时 peak 32767 全削波） | 定标校准 |

## 验证状态

- [x] vendor 改造完成（本表全部条目）
- [x] **native 测试全绿**（test/test_wmadec 4/4 PASSED：真实三体样本 65s 解码+reopen+garbage+裸解；peak 8191 vs ffmpeg golden 8030 咬合、durMs 717763 精确、audioOut 17.14MB 对账）
- [x] 真机 RTF 打点（M3：首帧 PCM/解码耗时；v2-29 起 5s 输速率遥测挂 WDAV_DIAG 开关）
- [x] 固件环境编译+真机端到端（M3-M5，2026-10-30：真机 WMA 连播跑通，PCM 交付≈实时、环填充 68~81%、零丢弃；断音根因见 docs/WebDAV订阅播放方案.md §8.2）

## 2026-10-30 追加（v3.2）

- **W13 header 即开闸**（`asf_stream.c` + `wma_api.cpp`）：见 `lib/AudioI2S/PATCHES.md` v2-31；修复"每集开头约 0.5s 无声且丢包数随喂入块大小变化"。
- **遗留取证**：设备与 native 参考解码的 PCM 逐样本比对工具 `tools/_wma_crc.cpp`（`tools/_build_wma_crc.sh` 构建）；多数帧差 1~2 LSB、个别帧 ~18%，解码参数一致，疑 `pow_m1_4` 浮点路径平台差异（待 ffmpeg 参考定论）。

## v3.5 解码正确性根修（2026-10-30 晚，docs/WebDAV订阅播放方案.md §8.2.3）

真机与 native 同症状：**输出是宽带噪声而非音乐**（ffmpeg 参考闭环实锤：441Hz 分量仅占
RMS 2.9%，过零率 0.31；ffmpeg 同文件 55.7%/0.027）。四个真 bug：

| # | 位置 | 缺陷 | 修法 |
|---|---|---|---|
| W13 | `rb_compat.h` | `#define ROCKBOX_BIG_ENDIAN 0` 对 `#ifdef ROCKBOX_BIG_ENDIAN` 无效 → 小端机走大端分支 → `IntTo64/fixtoi64` 字节序反转 → `bps` 垃圾 → `use_noise_coding` 该关却开 → 每帧位流错位（**主因**） | 删除该宏定义（改为 `#ifdef` 时 `#undef`），只保留 `ROCKBOX_LITTLE_ENDIAN` |
| W14 | `wma_get_vlc2_safe` | 自写 VLC 查表漏计子表层级消耗的 7 位（同符号 ours 3 位 vs 库存 10 位） | 改为调用库存 `get_vlc2`，保留原有边界防御 |
| W15 | `wma_decode_init` | `s->bit_rate = wfx->bitrate`（字节/秒）漏 ×8（FFmpeg 口径=比特/秒） | `* 8` |
| W16 | `wma_api.cpp f32_to_i16` | 右移 18（拿噪声解码当 golden 校准），正确 14 | `>> 14` + 饱和 |

验证：ffmpeg 现造 440Hz WMA 闭环 **逐样本相关 0.99999**（偏移 2342 帧=编码器延迟）、RMS 2023 vs 2048；
真实三体 003 **设备 0~5s 窗口与 native 逐位一致**（crc=F94BAE5F 及 abs/sq/max/aL/aR 全等）。

**逐窗口量化（真实文件 003，设备 vs native，每窗 220500 帧）**：W0/W1/W5/W6/W7 **逐位一致**；
W2/W3/W4 仅能量差 0.0010%/0.0001%/0.0018%、峰值相同（LSB 级舍入，不可闻）。无 sf-fail、无丢帧。
