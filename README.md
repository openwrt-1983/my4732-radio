# My4732Radio

基于 **ESP32-S3 + SI4732** 的开源收音机（LilyGo T-Display S3，ST7789 170×320 屏）。

一台设备同时是传统收音机、网络收音机、AirPlay/DLNA 推送音箱——**四个声源可以互相抢播**：抢播时先停掉正在播的服务、释放内存、硬件静音防暴音，新源起播后再解除静音；推送结束后自动恢复原来的声源和页面。

## 界面速览

| | | |
|:---:|:---:|:---:|
| ![开机](docs/手册图/boot.png) | ![收音机菜单](docs/手册图/menu_radio.png) | ![网收菜单](docs/手册图/menu_net.png) |
| ![网收源类](docs/手册图/net_src.png) | ![设置](docs/手册图/set_main.png) | ![天气](docs/手册图/menu_weather.png) |

## 功能特性

### 传统广播（SI4732）

- FM / AM / **SSB**（LSB/USB）全波段；SSB patch 按需载入，不占常驻内存
- 三种搜台模式 + 两段式防噪搜台 + **ETM 全频段扫频台表**
- RDS 电台名/文本跑马灯、场强·SNR 电平条、频谱信号页、刻度尺动画
- 预置台表 + 收藏 + **频率别名**（按精确 kHz 给任意频率改名，独立配置文件，不占预置槽）

### 网络收音机

- 三类播放源：本地订阅文本 / 在线电台分类目录 / 播客订阅
- 解码器：MP3 / AAC / m4a（含 HE-AAC 重封）/ WMA 定点 / FLAC
- 24 柱 FFT 频谱 + 峰值帽、ICY 歌名跑马灯、码率遥测
- 断供看门狗 + 解码停摆判据自愈，断流自动恢复

### 推送播放（AirPlay / DLNA）

- **AirPlay 接收**（iPhone / iTunes 直推，含 AirPlay2 buffered 流）与 **DLNA 渲染器**，设置菜单按需启用
- 与 FM / 网络收音机构成**四声源抢播矩阵**：互拆抢播、停车让位、恢复账三守卫，推送结束自动回声源、自动回页面
- 真客户端全链验证（pyatv + iPhone 实推，非仅脚本级）

### 订阅与网盘

- **WebDAV 订阅播放**：目录浏览点播、断点续播、alist / Synology / OpenWrt(lighttpd) / rclone 等多服务端兼容（Digest/gzip 等异常给明确提示）
- **播客订阅**：RSS 全量入槽、单集连播自动下一集、播放中触发刷新当次完成（320×170 进度弹窗 + 结果反馈）
- **专辑解析下发**：喜马专辑 / RSS 由配套网站解析成纯文本清单推送到设备导入——设备端零解析、零第三方 SDK，512KB 字节门 + 三层容量帽防御

### 系统与运维

- **OTA 双槽升级**：失败回滚 + 心跳上报 + 远程配置（OTA/电台目录源双字段原子写）+ 配套独立发版管理平台
- **配置门户**：WiFi 扫码配网/手动添加、电台目录、天气城市、推送协议全部可在设备上配置；门户 WiFi-only 退化保底
- **全局日志门**：默认静音，串口一条命令开关，NVS 持久化，731 处打印统一收编
- 日历天气：双时间视图 + 农历 + 3240 城市码表 + 在线天气图标

### 远程控制（Web 遥控 / Android APK / Windows 托盘）

设备在同一局域网内提供完整的 Web 遥控服务，**与设备面板同权**——三种终端形态按场景选用：

| 终端 | 形态 | 特点 |
|---|---|---|
| **手机 / PC 浏览器** | 零安装网页 | 浏览器打开设备地址即用；页面支持 NAS / 设备双源供给，**页面升级零固件发版** |
| **Android APK**（`tools/apk`） | 几十 KB 纯容器壳 | 加载同一网页更新零发版；渲染进程被系统回收后自动重建、加载失败显示错误面板并自动重试 |
| **Windows 桌面托盘**（`tools/rc_desktop`） | **≈0.84MB 单 exe 绿色免安装** | Rust + WebView2（静态 CRT，无运行库依赖）；托盘常驻、关闭即隐藏、二次启动单实例唤出、可置顶、无边框自绘标题条、内置看门狗错误面板 |

遥控覆盖的功能（与面板全量对齐）：

- **FM/AM**：波段切换、计算器键盘直接键入频率（kHz/MHz 跨段自动切波段）、预置台与收藏管理、频率改名
- **网络电台**：播放源/分类浏览、点台实时回显、编码与码率显示
- **网盘播放**：WebDAV 目录树浏览点播、播放进度条拖动定位
- **配置中心**：WiFi 管理、OTA 服务器、天气城市、订阅源、WebDAV 凭据等 40+ 项配置，含手机友好的大文本编辑器
- **实时性**：SSE 状态推帧 + 快刷窗，操作毫秒级回显；设备自动发现，多设备并列管理

| | |
|:---:|:---:|
| ![PC 遥控](docs/手册图/rc_pc.png) | ![手机遥控](docs/手册图/rc_phone.png) |

### 开发与测试配套

- **PC 双模拟器**：脱机场景出图（`tools/build_sim.py`）+ Win32 可交互窗口（`tools/build_sim_win.py`），UI 开发与验收不依赖真机
- **native 单元测试**（Unity）：全部纯逻辑模块（解析器/状态机/协议层）均有测试，`pio test -e native` 一键运行
- **真机串口调试钩子**：读屏、拨轮/按键注入、场景直达，UI 回归可自动化

## 技术亮点

- **四声源抢播仲裁器**：FM / 网络收音机 / AirPlay / DLNA 的统一仲裁——先停旧服务释放内存、硬件静音防暴音、起播成功再解除、播放结束按恢复账自动接回；12 场景抢播矩阵全通过
- **极限内存治理**：8MB OPI PSRAM 全量调度（LVGL 池/大缓冲/任务栈分层落 PSRAM）、推送会话池化（碎片态 1KB 最大连续块也能出声）、>16KB 缓冲禁静态 BSS 纪律、DMA 描述符自适应降档
- **显示链路**：esp_lcd 官方公共 API + 真 DMA（i80 8-bit 并口），60+ FPS 渲染；绕开了上游 Arduino_GFX 的 DMA 句柄错位黑屏坑
- **中文 UI 全链路**：LVGL 9 + 自研 UI 框架；字库按 UI 字符集**子集自动生成**（`tools/gen_fonts.sh`，带字形覆盖率与 bitmap 体积双护栏），网收台名缺字经心跳上报、平台补字闭环
- **socket 非阻塞铁律**：全部长等待点 O_NONBLOCK + 短轮询（预编译 lwip 的 select/超时不触发是本构建的已知深坑），推送事件通道、Web 服务、串口均免疫睡死
- **可验证性**：真机串口钩子（读屏/拨轮注入/场景直达）+ 模拟器双形态 + native 测试 + 浏览器自动化，改动可回归

## 硬件

- LilyGo T-Display S3（ESP32-S3，8MB PSRAM）
- SI4732 收音芯片（FM/AM/SSB）+ 前端电路
- 旋转编码器（拨轮）+ 物理按键 + 功放/耳机输出

引脚定义唯一真源：[include/Pins.h](include/Pins.h)；接线与硬件登记见 [docs/硬件资源.md](docs/硬件资源.md)；屏幕驱动方法（改显示代码前必读）见 [docs/屏幕驱动方法.md](docs/屏幕驱动方法.md)。

## 快速开始

```bash
# 环境：PlatformIO + pioarduino 平台（arduino core 3.x / IDF 5.5），native 测试需本机 gcc
pio run                        # 编译固件
pio test -e native             # 纯逻辑单元测试
python tools/build_sim.py      # 模拟器：场景出图
python tools/build_sim_win.py  # 模拟器：Win32 可交互窗口
```

开发规范、烧录方法与踩坑清单见 [项目规范.md](项目规范.md) 与 [AGENTS.md](AGENTS.md)。

## 开源协议

本项目的自有代码以 **[GPL-3.0](LICENSE)** 发布，Copyright © 2026 My4732Radio 项目作者。

**任何基于本项目的衍生作品在再分发时必须：**

1. 以 GPL-3.0 继续开源全部衍生源代码；
2. 保留原版权声明与许可文本；
3. 显著声明所做修改；
4. 在作品的显著位置（关于页 / README / 发布说明任一）标注来源：

   > 本项目基于开源项目 My4732Radio
   > https://gitee.com/ieomkg/my4732-radio

   固件衍生作品建议同时在设备「关于」页保留一行来源标识。

> 注：个人自用（克隆、编译、烧录自玩，不对外分发）不触发上述义务；以上约束在「修改后再分发 / 集成进自己产品发布」时生效——这是 GPL-3.0 与所有开源协议的共同边界。

### 第三方组件与例外（不适用 GPL-3.0 的部分）

本仓库为聚合作品，以下目录/数据保留其各自原许可，使用时须一并遵守：

| 组件 | 位置 | 许可 | 特别约束 |
|---|---|---|---|
| AirPlay 接收栈 | `lib/AirPlay` | Non-Commercial License（上游 airplay-esp32，见 `UPSTREAM_LICENSE`） | **禁止商业用途**，商用需联系上游作者授权 |
| SSB patch 数据 | `lib/Radio/ssb_patch.c` | 上游数据来自 Vadim Afonkin（经 PU2CLR SI4735 库分发） | **库声明禁商用**，仅限个人设备自用 |
| ESP32-audioI2S | `lib/AudioI2S` | GPL-3.0（上游 schreibfaul1/ESP32-audioI2S） | 与本作品协议一致 |
| WMA 定点解码器 | `lib/WmaDec/src/vendor` | Rockbox GPL-2.0-or-later + FFmpeg LGPL-2.1-or-later 文件级混排 | 兼容 GPL-3.0，文件头保留原声明 |
| esp_audio_codec | `lib/EspAudioCodec` | Espressif Modified MIT | **仅限与 Espressif 芯片产品配合使用**（本项目即 ESP32-S3） |
| ArduinoJson | `lib/ArduinoJson` | MIT（上游 bblanchon/ArduinoJson v7.4.2） | — |
| 菜单图标 | `lib/MainMenu/icons` | MIT（Microsoft Fluent Emoji，经 `tools/gen_menu_icons.py` 转换） | — |
| 天气图标 | `lib/WeatherUI/icons` | MIT（Bas Milius） | — |
| DSEG7 数码管字体 | 远程控制网页内嵌 | SIL OFL 1.1 | 保留版权声明 |
| LVGL 图形库 | `lib/lvgl` | MIT（上游 lvgl/lvgl v9.6.0，已 vendor） | 保留版权声明 |
| PU2CLR SI4735 收音芯片库 | `lib/SI4735` | MIT（上游 pu2clr/SI4735 v2.1.8，已 vendor） | 保留版权声明 |
| 构建期平台包 | `platformio.ini` `platform` | pioarduino platform-espressif32（由 PlatformIO 自动安装） | 编译产物分发时随附各自许可 |

## 免责声明

本项目仅供学习与研究，按原样提供，不附带任何形式的担保。使用者需自行承担编译、烧录与使用风险。项目中涉及的 AirPlay、DLNA、蜻蜓 FM、喜马拉雅等协议/接口版权归各自权利方所有，相关功能的实现仅供个人学习交流，请勿用于任何商业用途。
