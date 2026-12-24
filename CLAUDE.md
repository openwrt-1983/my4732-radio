# CLAUDE.md

本文件为 Claude Code（claude.ai/code）在本仓库中工作时提供指导。

## 语言规范（必须遵守）

**本项目一切交流、文档、代码注释均使用中文。** 回复用户、写文档、写注释一律用中文；标识符（变量/函数/类名）用英文。完整规范见 [项目规范.md](项目规范.md)。

## 项目概述

基于 ESP32-S3 的 SI4732 收音机（FM / AM / SSB）。PlatformIO 项目，使用 Arduino 框架。

**当前状态：屏幕已点亮（真 DMA）**——LVGL 9.6 + **esp_lcd 官方公共 API**（`esp_lcd_new_i80_bus` + `esp_lcd_new_panel_st7789`，LCD_CAM + GDMA 异步 DMA 推屏）跑 FPS 测试 UI，实测 **60~63 FPS、CPU 占用 ~31%**（对照：此前软件位带版 56 FPS / 62% CPU）。参照 LilyGo 官方出厂固件（`T-Display-S3/examples/factory`）实现。串口监视器口 `COM38`（ESP32-S3 内置 USB-JTAG/Serial，VID 303A:1001）。收音机（SI4735 库）尚未接入。尚未初始化 git 仓库（已有 `.gitignore`，但没有提交历史）。

## 构建与烧录命令

固件环境 `lilygo-t-display-s3`（`default_envs` 默认，`pio run` 无需加参数）；另有 `native` 测试环境仅供 `pio test -e native` 使用（需本机 gcc，已用 `scoop install gcc` 装好）：

```bash
pio run                          # 编译（仅固件环境）
pio run -t upload                # USB 串口烧录（921600 波特率）
pio device monitor               # 串口监视器（115200 波特率）
pio run -t upload -t monitor     # 烧录并监视
pio run -t clean                 # 清理构建产物
pio test -e native               # 纯逻辑单元测试（lib/DialEncoder 19 用例，必须显式 -e）
```

测试放 `test/test_<名称>/`（Unity），纯逻辑模块（不依赖 Arduino/LVGL）才可进 native 测试。

## 硬件 / 配置要点

- **开发板**：（历史记录，2026-09-26 更正）LilyGo T-Display S3 整板，模组 ESP32-S3R8N16（16 MB Flash + 8 MB OPI PSRAM）；早期误记 DevKitC-1-N8"8MB 无 PSRAM"。
- **串口走原生 USB**（`ARDUINO_USB_CDC_ON_BOOT=1`、`ARDUINO_USB_MODE=1`）：`Serial.begin()` 后经 USB CDC 输出，监视器无需外接串口适配器。
- **硬件资源分配**：完整登记见 [docs/硬件资源.md](docs/硬件资源.md)。实测基准项目为 `E:\Work\Z-NAS-Drive\1-Develop\B-ESP32\esp32-test3-mini4732`：**LilyGo T-Display S3**（板载 ST7789 170×320，8-bit 并口，Setup206 配置，非 SPI）+ 外接 SI4732（I2C：SDA=18/SCL=17/RST=16/MUTE=3），引脚自洽无冲突。注意：框架库 public-Library 的 `User_Setup.h` 里那套 SPI 屏幕引脚（17/16/19/18）是废弃遗留，实际编译启用的是 `User_Setup_Select.h` 的 `Setup206`，不要沿用。
- **显示驱动链**：LVGL 9 → **esp_lcd 官方公共 API**（SDK 自带，IDF 4.4 即有 i80 并口支持）→ 板载 8-bit 并口屏（GDMA 异步 DMA）。**完整方法、关键配置、黑屏根因与弯路证伪记录见 [docs/屏幕驱动方法.md](docs/屏幕驱动方法.md)（改显示相关代码前必读）**。初始化顺序必须：`PIN_POWER_ON(15)` 拉高 → RD 脚手动拉高（esp_lcd 不接管）→ `esp_lcd_new_i80_bus`（`LCD_CLK_SRC_PLL160M`，像素钟 16MHz）→ `esp_lcd_new_panel_io_i80`（`trans_queue_depth=10`，`on_color_trans_done` 回调里 `lv_display_flush_ready`）→ `esp_lcd_new_panel_st7789` → init/invert/swap_xy(true)/mirror(false,true)（调头 180°）/`set_gap(0,35)`/disp_on → 补发面板专用序列 `s_lcd_st7789v[]`（官方 lcd_st7789v 原表，`len&0x80` 位表 delay 120ms）→ `lv_init()` + `lv_tick_set_cb()`。LVGL 缓冲必须 `MALLOC_CAP_DMA|MALLOC_CAP_INTERNAL`。颜色格式 `RGB565_SWAPPED` 字节流直喂 `draw_bitmap`。
- **DMA 路线教训（重要）**：**不可用** Arduino_GFX 1.4.6 的 `Arduino_ESP32LCD8`——它从 esp_lcd 私有结构"偷取"DMA 句柄，库内结构副本与 core 2.0.17（IDF 4.4.7）实际布局错位 4 字节 → 句柄无效、GDMA 永不启动（黑屏根因）；完全自建 LCD_CAM+GDMA 通路也未点亮（已放弃）。**正路是直接调 esp_lcd 公共 API**（esp_lcd 自己管 GDMA 完好无损），参照 `E:\Work\Z-NAS-Drive\...\T-Display-S3\examples\factory`（GitHub Xinyuan-LilyGO/T-Display-S3）。`lib/GFX-Library-for-Arduino` 本地库保留但当前不再被引用。
- **第三方库**（见 `platformio.ini` 的 `lib_deps`）：
  - `lvgl @^9.6.0` — 图形库，配置文件 `include/lv_conf.h`。**关键坑**：PIO 项目 `include/` 不传给依赖库，`build_flags` 里必须有 `-I include`，否则 lvgl 库用默认配置编译导致链接失败。中文用按需子集字体 `src/font_cn_*.c`（`tools/gen_fonts.sh` 生成）——**UI 增删汉字后必须重新运行该脚本**，否则新字显示方块
  - `GFX Library for Arduino` — 已弃用（`lib/GFX-Library-for-Arduino` 本地副本保留备用）；并口显示现走 **esp_lcd 官方公共 API**（SDK 自带，非第三方库），上游 1.4.6 的 LCD8 总线 DMA 有 bug 勿用
  - `PU2CLR SI4735` — 收音机接入时再加（当前未装）
- `.vscode/settings.json` 引用了本地 ESP-IDF v5.3.4 安装，但项目实际用 Arduino 框架构建——该设置与构建路径无关，不要被误导。

## 添加依赖库

新库加入 `platformio.ini` 的 `lib_deps`，下次编译时 PlatformIO 自动下载到 `.pio/libdeps/esp32-s3-devkitc-1/`。第三方库建议固定版本（`@^x.y.z`），并在 [项目规范.md](项目规范.md) 第 5 节登记用途。
