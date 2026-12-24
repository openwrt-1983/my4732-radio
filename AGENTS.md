# AGENTS.md

ZCode 等编码代理在本仓库中工作时必读。完整规范见 [项目规范.md](项目规范.md)，历史背景见 [CLAUDE.md](CLAUDE.md)。

## 项目最高指示（2026-11-08 用户定案，效力高于一切工作方式约定）

> **站在整个项目角度考虑，不要头痛医头，脚痛医脚。**

任何报障修复、方案设计、改动取舍，都必须先做全局影响分析（本改动触碰哪些模块、哪些在跑的链路、历史同类形态），禁止只看眼前表象就下补丁。配套工作法：报障先取证（串口日志/复现）再归因；修完必跑跨功能回归（受影响链路的既有验收场景）；方案文档必须含「影响面」章节。

## 项目终极目标（2026-10-22 用户定案，最高纲领——所有方案设计与关键决策必须遵守）

> **本机有三个声源：FM、网络收音机、推送（DLNA / AirPlay 二选一）。其中推送是常驻后台侦听。三个音源可以互相抢播；抢播时，先停正在播的服务，释放内存；在停播时，可先硬件静音，开启下一个播放源成功后，再取消硬件静音，避免暴音。交付稳定、不卡死、不死机的固件。**
>
> 推送协议在设置菜单「推送协议」单选：关闭 / AirPlay / DLNA / 都打开（**2026-11-08 用户拍板翻案：双开正式立项**——旧约束「资源不足换芯片后再支持」经内存治理三批+推送栈轻量化+窗口机制拆除后被实测推翻，双栈同待机 free=43K/会话链全通，见 docs/双开实验报告.md）。
> UI 约束：推送页与主页顶栏显示当前启用的协议（双开=双协议并列显示；关闭时都不显示）。

任何内存策略（如常驻化/PSRAM 化）、仲裁改动、服务生命周期调整，都必须逐条对照本目标自检兼容性（参考先例：§7.18 A1+推送栈 PSRAM 化立项时的五要素对照表，docs/音频推送终极形态方案.md）。

## 语言规范（必须遵守）

**本项目一切交流、文档、代码注释均使用中文；标识符（变量/函数/类名）用英文。** 完整规则见 [项目规范.md](项目规范.md) 第 2 节。

## 项目概述

基于 ESP32-S3 的 SI4732 收音机（FM/AM/SSB），LilyGo T-Display S3 开发板（板载 ST7789 170×320 8-bit 并口屏）。PlatformIO + Arduino 框架（2026-09-28 起 pioarduino 平台 / Arduino core 3.3.12 / IDF 5.5.5，解锁 S3R8 的 8MB OPI PSRAM；LVGL 池走 CLIB malloc 入 PSRAM，渲染缓冲留内部 DMA）。屏幕已用 esp_lcd 官方 API + 真 DMA 点亮（60+ FPS）。**git 已初始化**（master 分支，2026-09-30 自 v2-19 稳定基线起）。

分线现状（2026-10-01 复核；**本段只是概览，各功能权威状态以 docs/ 对应方案文档的「实现状态」章节为准**）：

- **收音机**（lib/Radio + lib/RadioUI，docs/收音机交互方案v2.md 迭代至 §43）：三搜索模式 / 全功能菜单 21 项（§36 算法+收藏+ETM 恢复）/ 波段轮盘 21 项 / RDS 信息条跑马灯（v2.14b 真机验收）/ RSSI·SNR LED 电平条（v2.11→v2.15b 真机验收）/ 两段式防噪搜台（v2.15）/ 刻度尺动画 / 后台播放（v2.16）/ 场强+频谱信号页 / **ETM 扫频（2026-10-28 恢复，菜单「ETM」=频谱后，独立临时台表，docs/ETM扫频恢复方案.md）**。**SSB patch 已内嵌按需载入**（lib/Radio/ssb_patch.c 15.8KB，进 LSB/USB 经 ensurePatchLoaded 装载 ~1s；SSB 域搜台恒走自研算法——芯片 SEEK 不支持 SSB）。
- **网络收音机**（lib/NetRadio + NetRadioUI + AudioI2S）：播放页全功能（FFT 24 柱频谱+峰值帽 / ICY streamTitle 歌名跑马灯 / 断供看门狗 / 遥测，真机验收过，见 docs/网络收音机播放页方案.md 附录 C）；解码器定档 esp_audio_codec v2-20（战报 lib/AudioI2S/PATCHES.md）；真机在跑 v2.21.x（含 netSvc OTA 会话归属 / RAM 回收 ~49KB 两轮修复）；**播放源三源切换（本地/订阅/QTFM）+ QTFM 类型分类已实施待看图**（docs/网络收音机播放源与QTFM方案.md v2.3：QTFM=蜻蜓逆向签名直链防御层【时间不可得降级裸链】+ 官方 classes 类型分类 13 类 1034 台虚拟分类段【资讯/音乐/交通…全实测存活】不占 8 类位，切源落分类列表；native 144 绿+固件编译过+sim 场景图，**未烧录**）。
- **OTA+心跳**（lib/OtaAgent）：双 OTA 槽 + rollback 已实证；v2.21.0 起 app1 在跑；发版链在用（tools/release_fw.py → OTA-Manager 平台上传/发布，公网 http://ieomkg.myds.me:20001/my4732radio）；管理平台=独立仓库 `OTA-Manager`（双通道/令牌/notes/缺字管理）；**附录 S 缺字上报已实施（2.25.0，未烧录）**：网收台名/标题缺字记录（NVS ≤10）→ 心跳 `&miss=` 上报 → 平台「缺字管理」页 → `tools/pull_missing_chars.py` 并入字库（gen_fonts.sh 自动跑字形覆盖率+bitmap 体积双护栏）。**门户"服务器配置"段（附录 P/P2/P3，真机验收 2026-09-30）**：OTA base_url + 电台目录源双字段原子写（POST /api/ota/cfg 契约六条）；**ota_get_base_url 编译期默认=公网 http://ieomkg.myds.me:20001/my4732radio**（NVS 未配置即回退，心跳/清单/升级/目录同步全走它；真机 NVS 现值已刷公网），清空配置=恢复默认（不再"关闭 OTA"）；**P3.1 契约违反修复**：hOtaSet 预校验曾传 out=NULL/cap=0 违反 OtaUrl cap≥MAX+1 契约→一切合法 URL 恒 422（mock 不校验 POST 故页面验收未暴露，真机 POST 首曝）——已传真缓冲修复；门户段序=服务器配置在 WiFi 设置之后（用户定案）。
- **日历天气**：v1.3.1 双时间视图（待烧）；**WiFi 扫码配网** v3.1 在用；**设备配置门户** v6（电台列表全集化+服务器配置段，真机验收过；**附录 M FM 裸格式兼容+附录 N 全门户同类整治已实施待真机**——M=裸写 频率=名称 自动补 stationname= 前缀；N=天气清空拦截/NET 空目录拦截/serializeNet 提交边界裁 48B/FM 提交体规范化重建（消四类伪冲突）/导入空[FM]·0条·>8类·单类32KB硬错/冲突重发守卫/mock 三处同账，**设备端 ctxClipUtf8 修 N-1 脏槽（字节劈字符→装载拒→回退/reseed）+存量 head[64] 劈 CATEGORY_NAME 值 bug**；node check.js 163 用例+native 227 用例全绿；mock 天气搜索已接真实 3240 条码表、FM/NET POST 已落存——假数据勿当真；**附录 O 已实施待真机**：天气清空=恢复默认城市（设备端空串幂等删 key+hWeatherGet 空回显+hWeatherSet 类型门防静默清空）、配置文件往返闭环（导出空段省略+导入空段=不动+零段友好提示）、NET 段「恢复出厂目录」按钮（POST /api/net/reseed 两次确认）、configDelNetCat 校验提位；check 170+native 241 绿+浏览器五场景过；**附录 P WiFi 手动添加保证链已实施待真机**：判据=/api/status 设备态直读（已联网不试连防断管理页面/未联网当场试连就地呈现不复用 4s 跳转/409 busy 显式话术），失败追问保留删除（按 SSID 复核定位+保留代价 12~15s），绿钮防呆+Enter 添加+删二次确认+优先 idx0 禁用+wApi 错误呈现，设备端 idx 越界防护三处；mock status/list 动态化+测试钩子；check 171 绿+浏览器六场景过）；遗留：带凭据进门户 softAP 不可见（方案附录 J.2）。
- **设置菜单扩展+全局音量 0-31**（lib/VolumeMap + SleepTimer + SettingsUI）：已实施，互审 2 轮 PASS-WITH-NITS 采纳完毕，待烧机验收。
- **收音机频率改名**（2.26.49，2026-11-20，docs/收音机频率改名方案.md §12）：RC 页「收音机」Tab 当前频率 hero `✎`；独立 `/cfg/radio/freqalias.json`（精确 kHz；别名 > 预置名 > RDS > fmnames > 内置），不占预置槽；120 条/12KB；`session+rev` 应用确认；`writeAtomic` 主坏备好保留有效 `.bak`；预置编辑器改读 `stn`（修台名丢失/50k 精度）+ `s_presetNames` 跨段修复 + `fm/presets?band=19` ALL 分页。固件已串口烧 COM43；页面 `20261120f` 三副本已就绪并已部署 NAS（公网 app.js sha `8e7ede9e…`，设备壳实测加载新页且有 ✎）。
- **网收源类弹层视觉**（2.26.2，2026-11-11 用户三轮反馈）：面板 1px 暗品牌色描边 + 6px 圆角 +
  四周 2px 出水/3px 内衬（=网收长按菜单同款）；「刷新」行加循环箭头图标 + 8px 留白 + 右侧
  chevron；图标/文字按真实字体行高（cn_16 19/sym16 18）垂直居中。
- **播放中强制刷新订阅**（2.26.2，docs/播放中刷新订阅方案.md）：网收/播客播放中触发
  订阅刷新 = 当次强制完成（暂停本地播放腾内存/网络 → 竞技场借 14336B 静态栈跑同步 →
  自动恢复播放；推送 tier1 不停、tier2/tier2.5 兜底），320×170 进度弹窗 + 结果反馈；
  输入门在 AppUI 双入口，RC/推送窗口内拒绝。串口测试口 `~s1`（电台）/`~s2`（播客）/`~s?`。
- **订阅网站解析下发 B 方案**（2.26.51，2026-12-01 全链交付+真机 PASS，docs/订阅网站解析下发方案.md §15）：
  网站（OTA-Manager `/podapi/parse` 异步 job，无 token 仅 SSRF+限流）解析喜马专辑/RSS →
  设备端纯文本 → RC 页 txt kind=4 推送 `/pod/prepared.txt`（512KB 门+`#PODPREP 1` 协议头，
  RC_BODY_MAX 2048/chunk 1440）→ PodSub **mode 2** importPrepared 流式入槽（零设备解析
  零喜马 API，512/2048/16 三层帽，两遍法空间预检）；设备端喜马解析器**彻底删除**（mode 0/1
  专辑页只留提示）；代际计数 s_reqGen/s_consGen 替换 bool pending + force_settle(ok,msg,gen)；
  强制刷新 mode 2 轻量路径（零停播零竞技场）；RC 页解析面板/job 轮询/mode 2 展示态+退出按钮
  （戳 20261201a，NAS 已部署）；NAS 侧 Node 152 绿+native 513 绿+check 296 绿；真机铁证
  87/87 集全量下发导入+`first-pcm` 出声+`~P` 轻量刷新 12s 收口 hwm=10940。**OTA-Manager
  部署铁律：--upload 后必须 --npm 再 --start（原子换目录抹 node_modules）**。固件已串口烧
  COM43，未 OTA 发版。
- **挂账清单**：v2.15 / v2.15b / v2.16 / 设置菜单 四批已过 PC 验收攒待烧，须集中真机回归；主菜单彩色图标三套候选（F3D/Twemoji/OpenMoji）选版中（tools/gen_menu_icons.py）；门户附录 J.2；频率别名 NAS 页面部署 + 别名导出/列表管理。

PC 模拟器：`python tools/build_sim.py`（场景出图）/ `python tools/build_sim_win.py`（可交互 sim/sim_ui_v2.exe；**exe 被旧窗口占用时脚本自动 taskkill 重链，无需手工处理**——2026-10-12 用户定案）。串口调试钩子：`N` 网收页、`G` 门户、`Y`/`Z` 休眠定时、`Q` 读屏、`O` 后台播放、`A<页>` 直达切页、`I` 单发长按、`J<码>` 单发拨轮（**双字节 CDC 分包竞态：批量序列勿用，见 'z'**）、`z<序列>` 批量拨轮注入（数字=开菜单+旋 N 格/u/d/c/l/r 焦点归零/T 休止——ETM 批新增，真机 UI 自动化首选）、`k<键号><手势>` 物理键注入（键1-3+手势 0单击/1双击/2长按——ETM 键绑定专项）。UI 改动流程：方案文档 → 互审 → 用户确认 → sim 出图给用户 → 点头才烧录。

**模拟器自动刷新纪律（2026-10-12 用户定案，强制）**：凡改动 `lib/`、`src/`、`sim/` 下任何影响 UI/渲染/交互的源码，交付前**必须自动重编两个模拟器**（`build_sim.py` + `build_sim_win.py`，后者管可交互 exe，改了 UI 源码只重编 sim.exe 不算刷新完成）并在答复里告知"模拟器已刷新"——**不等用户提醒**；只改纯逻辑/文档/工具脚本则不必。验收铁律配套：给用户的出图必须来自本次重编的产物（防"改了 A 出的是旧 B"假象）。

## 目录结构

```
src/            main.cpp（仅初始化与主循环调度）+ 中文字体文件
lib/            私有模块库（AppUI / MainMenu / BootAnim / DialEncoder / Battery / Brightness / RadioBands / Radio / RadioUI / NetRadio / NetRadioUI / Weather / WeatherParse / WeatherUI / LunarCal / WifiCreds / WifiProv / WifiProvUI / SettingsUI / ArduinoJson(vendor) 等），每模块一个目录
include/        Pins.h（全部引脚定义，唯一来源）+ lv_conf.h
test/           Unity 单元测试（test/test_<名称>/，仅纯逻辑模块）+ samples/（真实响应样本）
docs/           硬件资源.md（引脚登记）、屏幕驱动方法.md（显示必读）、拨轮手势能力.md、收音机功能方案.md（v19 驱动方案）、收音机交互方案v2.md（交互现行）、日历天气方案.md、WiFi配网方案.md（扫码配网现行）
tools/          gen_fonts.sh（中文字体子集生成）、gen_net_config.py / gen_weather_icons.py / gen_lunar_table.py / gen_prov_page.py / collect_weather_chars.py（生成链）、build_sim.py / build_sim_win.py（PC 模拟器）
sim/            PC 模拟器（LVGL 脱机渲染：场景出图 + Win32 可交互窗口 + radio_stub/weather_stub/wifi_prov_stub 假体）
```

- 业务逻辑下沉到 `lib/` 模块，`main.cpp` 保持轻量；每个模块一对 `.h/.cpp` + `library.json`
- **禁止魔法数字**：引脚全部走 `include/Pins.h`；改接线须同步 docs/硬件资源.md

## 构建与测试命令

```bash
pio run                        # 编译（默认环境 lilygo-t-display-s3；core3/pioarduino。
                               # Git Bash 下须 `env -u MSYSTEM pio run`，否则 idf_tools/工具链安装被 MSYS 检测拒绝）
pio run -t upload              # 已不可用：esptool 4.5.1 对内置 USB-Serial/JTAG stub 必失联
python tools/esptool412/esptool.py --chip esp32s3 --port COM3 --baud 460800 \
  write_flash 0x0 .pio/build/lilygo-t-display-s3/bootloader.bin \
  0x8000 .pio/build/lilygo-t-display-s3/partitions.bin \
  0xe000 "C:/.platformio/packages/framework-arduinoespressif32/tools/partitions/boot_app0.bin" \
  0x10000 .pio/build/lilygo-t-display-s3/firmware.bin   # 烧录（先 pio run；core3 迁移后 boot_app0 路径去掉版本号后缀；分区表已固化为项目根 partitions.csv，布局与 core2 期一致）
pio device monitor             # 串口监视器（115200）
pio test -e native             # 单元测试（-e native 必须显式指定；需本机 gcc）
```

**boot_app0 段（0xe000）不可从烧录命令中删掉**（2026-09-30 OTA 方案注记）：它写入
otadata（ota_seq=1→ota_0），保证串口烧录的新固件永远从 app0 启动——OTA 升到 app1 后
再串口烧录不删此段才能正常生效（docs/OTA与心跳上报方案.md §1.1）。OTA 发布链路：
`python tools/release_fw.py` → 产物拷 NAS `/fw/`（nginx 样例 tools/nginx_my4732.conf.sample）。

烧录端口是 **COM3（ESP32-S3 内置 USB-Serial/JTAG，VID 303A:1001）**，2026-09-28 起板子不再枚举为 COM38 原生 CDC。

固件环境名是 `lilygo-t-display-s3`（项目规范.md 第 6 节写的 esp32-s3-devkitc-1 已过时）。

## 关键坑（改代码前必知）

1. **显示驱动只走 esp_lcd 官方公共 API**（`esp_lcd_new_i80_bus` + `esp_lcd_new_panel_st7789`，SDK 自带）。上游 Arduino_GFX 1.4.6 的 LCD8 总线在 core 2.0.17 下 DMA 句柄错位 4 字节（黑屏根因），**勿用**；`lib/GFX-Library-for-Arduino` 是弃用的本地备份，未被引用。初始化顺序与专用命令序列见 [docs/屏幕驱动方法.md](docs/屏幕驱动方法.md)——**改任何显示相关代码前必读**。
2. **LVGL 配置**：PIO 的项目 `include/` 不传给依赖库，`build_flags` 里的 `-I include` 必须保留，否则 lvgl 用默认配置编译导致链接失败。
3. **中文字体按需子集**：内置 montserrat 只有 ASCII。UI 增删汉字后**必须**重新运行 `bash tools/gen_fonts.sh` 并同步脚本里的 CHARS 字符集，否则新字显示方块；`-D LV_LVGL_H_INCLUDE_SIMPLE` 不可删。
4. `.vscode/settings.json` 引用的本地 ESP-IDF v5.3.4 与构建无关（实际走 Arduino 框架），不要被误导。
5. 硬件耗时操作放 FreeRTOS 任务，主 `loop()` 轻量；ISR 内不做耗时工作、不加锁、不打印。
6. **core3/pioarduino 环境（2026-09-28 迁移）**：Git Bash 下构建/烧录用 `env -u MSYSTEM` 前缀；工具链包是"桩包"（真实编译器在 `packages/toolchain-xtensa-esp-elf/xtensa-esp-elf/bin/`，由 scripts/core3_env.py 挂 PATH）；LVGL 池走 CLIB malloc（**>4K 分配优先 PSRAM——core3.3.12 sdkconfig CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=4096 实测，2026-10-21 §17.21 纠正旧">16K"口径；≤4K 小额落内部堆，页面级对象树的内部堆开销可用 heap_caps_malloc_extmem_enable 创建窗改向，见 docs/半圆波段轮盘方案.md §17.21**），`[MEM]` 打印口径为内部堆/PSRAM 剩余；esp_adc_cal 旧组件与 analogRead 互斥（电池已改 analogReadMilliVolts）。

## 约定

- 命名：类大驼峰、函数/变量小驼峰、常量全大写下划线、文件名与主类一致（详见项目规范.md 第 4 节）
- 新增第三方库：固定版本写入 `platformio.ini` 的 `lib_deps`，并在项目规范.md 第 5 节登记
- 提交信息格式：`<类型>: <中文描述>`（如 `feat: 实现旋钮调频功能`）
7. **framework-arduinoespressif32 的 NetworkServer 补丁（2026-09-28 门户修复）**：core3.3.12 的
   `NetworkServer::begin` 用 IPv6 通配监听，IDF 5.5.5 lwip 下 IPv4 连接收不到 → 配网门户所有
   API 无应答（扫描空/手动添加失败）。已在
   `C:/.platformio/packages/framework-arduinoespressif32/libraries/Network/src/NetworkServer.cpp`
   给 begin() 打补丁：ANY/IPv4 地址走 AF_INET 监听，仅显式 IPv6 地址走 AF_INET6。
   **`pio pkg update`/重装平台会覆盖此补丁**，覆盖后配网必挂，需按此条重打。
7a. **lvgl 的 lv_label.c 堆损坏防御补丁（2026-10-14 真机 87 双崩取证）**：LVGL 9.6.0（最新
   release，无 patch 版可升）的 `lv_label_refr_text` 把 `update_layout_completed_cb` 以
   user_data=obj 挂到 display 全局事件链，**堆被越界写踩坏时 user_data 被改写 → 析构侧
   按 user_data 精确匹配的摘除失配 → 回调带野 obj 残留 → 每帧布局完成解引用崩**
   （真机两次 LoadProhibited 野指针 0xCCE504E2/0xCE393040=流数据形态实锤）。已在
   `.pio/libdeps/lilygo-t-display-s3/lvgl/src/widgets/label/lv_label.c` 的
   update_layout_completed_cb 打补丁：disp 改从事件 current_target 拿（不经 obj 反查）+
   obj 内存区域粗校验（PSRAM 0x3C00~0x3DFF_FFFF/内部 SRAM 0x3FC8~0x3FFF_FFFF，零解引用
   拦野指针）。治本防线（rect clamp）在 lib/NetLogo/NetLogo.cpp nlOutFunc（TJpgDec rect
   越界即踩 s_acc 邻块=真凶候选）。**`pio pkg update`/重装依赖会覆盖 lvgl 补丁**，覆盖后
   堆损坏形态复现，需按此条重打（补丁版全文备份在 tools/patches/lv_label_9.6.0_patched.c，
   直接 cp 回 .pio/libdeps 同路径即可）。
8. **core3 真机暴露的门户/存储层坑（2026-09-29 修复）**：
   - `FS`（vfs_api.cpp）对路径**无条件拼挂载点前缀**：挂载在 `/cfg` 时 `LittleFS.open("/cfg/net")`
     实际落 `/cfg/cfg/net`——ConfigStore 全部 FS 路径必须是挂载点相对（`/net/...`）；
   - core3 `WebServer` 默认只收集 2 个预置 header，自定义 header 必须
     `collectHeaders(keys, n)` 显式注册，否则 `header("X-Prov-Token")` 恒空 → 写接口全 401；【2026-10-03 注：该机制设计期提出、实现从未落地（v3 去令牌）；现行写接口防线=apiWriteGuard（存储态+500ms 限流），勿当既有能力引用】
   - ArduinoJson v7 `doc["k"] | 0` 以字面量类型（int32）承接，uint32 值 >2^31 溢出归 0，
     须 `as<uint32_t>()`（ConfigStore manifest crc 曾因此永装载失败）；
   - ConfigStore 凭据仓在 NVS，与 LittleFS 无关：存储未初始化不得拦凭据写（apiWriteGuard needStorage=false）；
   - 构建验证**禁止** `pio run | grep | head` ——head 关闭管道 SIGPIPE 杀死编译，`&&` 后续
     烧录用的是旧 bin（本次排障的最大干扰源）。
9. **大内存缓冲区严禁静态 BSS（2026-10-10 网络全废事故）**：新增 >16KB 的常驻缓冲必须走
   运行期 `malloc`（ESP-IDF 下 >16K 自动落 PSRAM），**不得用 `static uint8_t buf[...]` 静态
   数组**——BSS 进内部 DRAM，109KB 静态数组把 DRAM 静态占用从 ~97KB 抬到 63%（206KB/320KB），
   **饿死 WiFi/LWIP 栈致网络功能完全失效**（v2.23.36 事故，v2.23.37 修复）。速查：
   `pio run` 尾部 RAM 百分比即静态占用；sim 侧对应坑=LVGL 实跑 128KB TLSF 池（lv_conf 写
   CLIB 但行为分裂），109KB 单块 lv_malloc 必失败——sim 用 stdlib malloc、真机亦同（自动
   PSRAM），两端写法统一为 `malloc`。
9a. **socket 一切长等待点禁止阻塞调用（2026-10-17 AirPlay 战役 118/119/129/130 四轮实锤）**：
   本构建预编译 lwip 的 `SO_RCVTIMEO`/`select` 超时**永不触发**；阻塞 `recv`/`accept` 长期
   等待后**连数据到达都可能不唤醒**（概率性）。唯一已验证存活模式=`fcntl(O_NONBLOCK)` +
   `MSG_DONTWAIT` + 短轮询（20~100ms）。**修睡死必须遍历全部等待点**（accept/每连接读/
   连接池——129 修 slot recv 漏了 accept，暂停恢复照样全死，130 才收口）；EAGAIN 就地判读
   防 stale errno 粘滞（对端关闭被误判「再等等」=僵尸连接）。非阻塞读约定：首段未消费
   字节遇 EWOULDBLOCK 上抛调用方节流，半包态内部续等。详见 项目规范.md §11.1。
9b. **移植上游代码：同名接口逐个对语义 + 初始化序列逐项对账（2026-10-17 AirPlay 26 版战役）**：
   ①统计/回调接口返回错量纲=依赖引擎全盘失真且表象是玄学（`audio_output_get_pipeline_us`
   应返 DMA 在途时长误返累计提交 → 每秒漂负 44ms → 50% 丢帧=语速 2×，128 版最深的坑）；
   ②start 序列漏一项 init=运行期 NULL 崩溃（107 漏 playback_control_init、102 漏 hap_init）；
   ③上游注释里的模型/估值警告连注释一起移植（126 DMA 环延迟写死少算 29ms）。对账方法=
   与上游**同名函数逐行 diff**。其余跨功能成规（WiFi 生命周期位图、音频任务打印纪律、
   限频打印≠真实速率、取证 SOP）见 项目规范.md §11。
10. **WebDAV（定阅播放）三项固化（2026-11-11 2.26.3 真机根因，详见 WebDAV 方案 §13）**：
   - `Audio::b64encode` 容量预检**不得**按「blockend 最坏 3 字符 + NUL」判：
     `base64_encode_expected_len` 已含 `=` 补齐位；旧判据 `len+3+1>cap` 会把
     「user:pwd 长度 = 3 的倍数」的合法凭据全判失败（`radio:AbCdEf`=12B 实证）→
     Authorization 头静默丢弃 → 每集 401 网页 → decode-fail 连跳。
   - PROPFIND 必须处理 `Transfer-Encoding: chunked`（Synology 常态）：块头会落进
     `<D:href>` 文本（播放 URL 出现 `%0D%0A1f40%0D%0A`），且无 Content-Length；
     先去分块再扫 XML。响应缓冲 384KB PSRAM（57 条《三体》实测 58KB；原 48KB
     截成 45 条）。纯逻辑 `webdav_head_is_chunked` / `webdav_dechunk_inplace` 有
     native 用例，改动必跑 test_webdav。
   - 串口 `Q` 读屏走 `lv_snapshot` L8 重渲染：旋转/动画小对象会出现横向条纹或
     残影（诊断伪影）。判 UI 渲染问题以 **sim RGB565 帧**为准，勿据 L8 截图下结论。
   - **OpenWrt 兼容批（2026-11-19，已实施待真机，详见 docs/WebDAV兼容性修复方案.md）**：
     `D:href` 按 RFC 4918 归一（服务器根相对路径或绝对 URI，**不是 cfgUrl 后缀**）；
     URL 允许带路径（alist `/dav`、filebrowser `/webdav`），请求路径必须单斜杠拼接
     （alist 对 `//dav/` 实测 405）；XML 扫描命名空间无关（默认命名空间/任意前缀 +
     标签名边界防 `<responsedescription>` 误配）；旧版 lighttpd（≤1.4.54）绝对 href、
     LF-only 头、Digest 401（-402）/gzip（-117）均有明确处理。改 WebDAV 必跑
     `test_webdav`（36 例）+ 真实服务端 E2E（rclone/alist/lighttpd 四场景）。
11. **AirPlay2 buffered（TCP）输出泵不可随 realtime 任务合并（2026-11-11 2.26.4 iPhone 真推）**：
   2.25.30 会话任务合并把 `audio_output_pump()` 并入 realtime `receiver_task`，但
   AirPlay2 buffered 流由 `buffered_audio_task` 收包解码、**没有 receiver_task** →
   PCM 只进环形缓冲、无人写 I2S：元数据/进度条正常、`[buf] q` 无界增长、无 `[out]`
   行、完全无声。成规：**合并/删除任务时逐个流模式核对消费端**（realtime 绿≠buffered
   绿，自动化 `raop_send.py` 只覆盖 UDP realtime，iPhone 真推=AirPlay2 buffered）。
   修复=buffered 任务每轮收包前先排空环到 I2S（泵放 nearly-full 等待之前，防死锁）。
12. **AirPlay2 控制面不可用 RAOP v1 脚本验收（2026-11-11 2.26.5，真客户端 pyatv 实锤）**：
   - 测试端必须用真实 AirPlay2 客户端（pyatv 0.18 + HAP pair-setup PIN 3939，关闭
     MRP 隧道）——`raop_send.py` 只是 UDP/RAOP v1，检测不到事件通道/type130/加密
     音频等控制面缺陷。
   - 事件端口任务禁止 `select`（§11.1）：select 超时永不触发 → 第一次会话的事件
     任务卡死 → 第二次 SETUP `rtsp_start_event_port_task` 等 1s 不退返回 500 →
     iPhone 重试/死机。改非阻塞 accept + 50ms 轮询。
   - `SETUP streams[type=130]` 是 AirPlay2 **数据/控制通道**（TCP HAP），不是音频：
     必须单独开 TCP 监听并回 `streams[0].dataPort`；当音频流处理会把 UDP 端口回给
     发送端 → TCP connect 被拒（WinError 1225）。
   - codec 注册表必须含 `ct=1`（L16 PCM）；否则真客户端 raw PCM 被当 ALAC。

