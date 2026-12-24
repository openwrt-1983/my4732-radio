# AAC 解码器升级方案：esp_audio_codec 集成（可切换）

> 状态：v2（已互审修订，P0×2 + P1×5 归并）待用户拍板
> 日期：2026-09-30
> 背景：v2-19 战役定档"SBR 编译级关闭"换来流畅（解码 41.8→9.1ms/帧）但 AAC+ 台高频受损；本方案以官方解码器恢复完整音质，保住流畅。战报：lib/AudioI2S/PATCHES.md v2-14~v2-19。

## 1. 目标与验收标准

| 项 | 标准 |
|---|---|
| 音质 | AAC+（HE-AAC）台 SBR 高频完整（对比 v2-19 的 >12kHz 缺失，用户盲听可辨） |
| 性能 | **解码耗时/帧周期 ≤55%**（归一化指标：24k-core SBR 流=≤23.5ms@42.7ms 周期；LC 48k 流=≤11.7ms@21.3ms 周期）+ 30 分钟 pcmDrops=0。注：v2-19 的 9.1ms 是 SBR 关半工作量、v2-18 的 41.8ms 是全速 SBR、esp 开 SBR 是 48k 输出——三者不同口径，A/B 报告须标注 |
| 稳定 | AsiaFM 系 + CNR/大猫/LOVE972 全台 30 分钟零断流（pcmDrops 不增）、无崩溃 |
| 回归 | MP3/普通 AAC 台零变化；暂停/切台/播放页/看门狗全链路不回归 |
| 可退 | 编译宏一键切回 faad（v2-19 现状），一次构建恢复 |

## 2. 技术方案

### 2.1 组件接入

- **vendor 进 lib/（互审 P0 修订）**：PlatformIO 注册表实测无此包；真实组件 `espressif/esp_audio_codec`（components.espressif.com，v2.6.2，**预编译 .a**，src/ 仅胶水）。接入=vendor 整目录 + 手工 `-L lib/.../lib/esp32s3 -lesp_audio_codec` 链接 + 头文件 include 路径；S1 判据含**链接成功 + 最小运行冒烟**（open→喂 1 帧 ADTS→close，打印 esp_err 与堆差），不只编译通过。
- ABI 风险：.a 对 IDF 版本/工具链/优化级别的兼容需冒烟实证（组件声明 IDF≥4.4，我们 5.5.5+core3+-O2）；**.a 不可审计不可改**——v2-18/19 靠改源调优的手段消失，登记为已知取舍。
- 需要 ESP-IDF ≥5.0（我们 5.5.5 ✓）。

### 2.2 适配层（核心工作）

新增 `lib/AudioI2S/src/aac_decoder/aac_decoder_esp.{h,cpp}`，实现与 faad 版 `AACDecoder` 相同的 `Decoder` 基类接口（Audio 库内部多态选择，零侵入）：

```cpp
class AACDecoderEsp : public Decoder {
    // esp_audio_dec_open(AAC_ESP, cfg) / esp_audio_dec_process(...)
    // 输出：int32 立体声交错的 int16→int32<<16（对齐 faad 版 outbuf 约定）
    // 采样率/声道：esp_audio_dec_get_info 解码首帧后上报（自动覆盖 24k/48k 切换）
    // 帧对齐：esp_audio_codec 内部缓冲分块喂入（按官方 streaming 示例），无需自行对齐 ADTS
};
```

- 实例化点用编译宏二选一（`USE_ESP_AAC_DEC`，platformio.ini build_flags；**每次 S2/S4 反向构建验证关宏路径可编译**）。
- **接口逐条映射表（互审 P1 修订，"零侵入"说法作废）**：
  ① 触点三处：createDecoder（Audio.cpp:400）/ include / decodeContinue 的 `res == AACDecoder::AAC_ID3_HDR` 按类名引用（需改判定方式）；
  ② `getOutputSamples()` 必须返回**跨声道总样本**（调用侧会 ÷channels）——esp 只给字节 → ÷2，错则复现 v2-17 半速怪声；
  ③ 单声道流复刻 mono→L/R 复制（faad 版 aac_decoder.cpp:207）；
  ④ faad 错误码 -21（声道变化自愈分支 Audio.cpp:5573）无 esp 等价——映射到"reset+重进"自愈；
  ⑤ ID3 特例返回码（100）：esp 路径在适配层自行检测 ID3 头并转译；
  ⑥ `setRawBlockParams`（M4A/raw 模式）必须实现，ADTS↔raw 切换=**重建 handle**（不可混用）；
  ⑦ reset 语义：直连 `esp_aac_dec_reset`，**禁止 close/open**（避免切台反复 malloc 51KB 在碎片堆 MEM_LACK）；QMF 历史跨帧状态切台必须归零。

### 2.3 栈与内存（互审 P0 修订：S1 前置硬门禁）

- **栈**：esp_audio_codec 官方要求解码任务栈 ~20KB。现状：`xAudioStack[3500]`（StackType_t 数组=14000B .bss，但 IDF xTaskCreate 栈参数口径=字节，上游注释"in words"有误）→ 改 `alignas(16) uint8_t xAudioStack[20480]` + 深度 20480（净增仅 ~6.5K）；SBR 开/关两态各测一次 `getHighWatermark()` 取证；扩容后复测 ensureAudio 双指标门槛（40K/6K）在配网碎片化堆路径仍过闸（防重演 2026-09-28"配网后播不了"）。
- **工作集**：esp_audio_dec 无 heap-caps 配置入口（实测头文件核实），内存分配不可控——S1 冒烟实测 open 前后 INTERNAL/SPIRAM 剩余与最大块；官方数据 AAC-LC 48k≈51.2KB heap（不含栈，AAC+ 更高）。**MEM_LACK 降级路径：运行时探测失败→自动回落 faad**（不卡死）。
- 输出转换：esp 输出 int16 交错，用 m_outBuff 尾部原位反向扩展（int16→int32<<16）省 8KB 临时缓冲。

### 2.4 验证管线（全部复用今天基建）

1. 适配层内复刻解码耗时插桩（avg/max µs/帧，500 帧一行，level-3 门控）；
2. 帧自洽日志（rate×samples）+ evt_log 接线照用；
3. 断流计数/遥测行照用（CORE_DEBUG_LEVEL 升 3 即全开）；
4. 真机流程：`'N'` 续播 AsiaFM 系（AAC+ 代表）→ 采 3 分钟看耗时数字 → 用户听感对比 v2-19（高频是否回来）→ CNR 等其他台回归 → 30 分钟耐久。

### 2.5 决策点（数据说话）

- 若 esp_audio_codec 全速 SBR 实测 >35ms/帧（S3@240MHz 也撑不住）→ **放弃集成**，保持 v2-19 定档，本方案归档"已验证不可行"（这本身是有价值的结论）；
- 达标（≤55% 占用）→ 定档 esp_audio_codec 为默认，faad 保留为回退宏；
- 不达标 → **先评估修复 libfaad SBR_LOW_POWER 的堆损坏路径**（源码可控、省 30~50% SBR 算力，可能落在达标区；互审补充的中间路）→ 仍不行才归档"已验证不可行"保持 v2-19。

## 3. 风险与对策

| 风险 | 对策 |
|---|---|
| PlatformIO 拉取组件失败/版本不兼容 | S1 冒烟最先做；失败则 git 子模块/vendor 进 lib/（同 AudioI2S 先例） |
| HE-AAC 性能仍不达标 | 决策点 2.5：数据裁决，回退零成本 |
| 流式分块喂入对齐问题（esp_audio_dec 期待整帧？） | 按官方 streaming 示例实现；若需整帧，适配层做 ADTS 帧长解析（faad 版已有可借鉴逻辑） |
| HLS/TS 路径（CNR）差异回归 | S4 全台回归门禁 |
| Arduino loop 环境外调用（音频任务上下文） | esp_audio_dec 线程安全（无内部全局态），与 faad 同用法 |

## 4. 实施步骤

S1 vendor+手工链接+最小运行冒烟（判据=链接成功+open/一帧/close+堆差实测+栈水位基线）；
S2 适配层+编译开关（含 int16→int32 转换/mono 复制/字节核算的 **native 单测**；反向构建验证）；
S3 真机 A/B（归一化耗时指标+听感盲测 v2-19 vs esp）；
S4 全台回归（网络台 + **本地 .m4a/.aac/ID3 用例**）+30 分钟耐久；
S5 定档+文档归档（PATCHES v2-20、项目规范第 5 节）+git 提交。
