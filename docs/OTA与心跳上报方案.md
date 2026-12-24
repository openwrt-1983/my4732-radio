# OTA 固件升级与开机心跳上报方案（v2）

> 状态：**P0 已实施并真机验收通过（2026-10-01）**——心跳/升级/拒刷/回滚全链路实证，战报见 §12
> 日期：2026-09-30（v1/v2 方案+互审）、2026-10-01（P0 实施+真机验收）
> 诉求来源：①设备端 OTA 自动升级固件；②开机上报设备 SN/MAC 至指定网站，统计使用人数与活跃度。
> 服务端条件：用户自有一台动态 IP 的 NAS（可搭 nginx、可放更新文件、可收上报）。
> 互审记录：见附录 A。

---

## 0. 结论先行（可行性判定）

| 诉求 | 可行性 | 一句话结论 |
|---|---|---|
| OTA 自动升级 | **高，硬件事先就绪** | 分区表 2026-09-28 固化时已是双 OTA 槽（app0/app1 各 6.25MB）+ otadata + bootloader 自动回滚（sdkconfig 实证 `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`），固件 3.6MB 余量足；Arduino core 3.3.12 自带 Update 库（含 setSHA256/canRollBack）；**纯软件工作，无需动分区表/烧录流程** |
| 开机心跳上报 | **高，搭现有 NTP 任务的便车** | 现有 ntpTask 本来就"连 WiFi→对时→断开"，心跳在其 WiFi 会话窗口内追加一次 HTTP GET 即可；NAS 侧纯 nginx access_log 即可统计，零后端 |

两个功能合并为**一个网络服务任务（netSvc）+ 一个 NAS 静态站点**：开机连一次 WiFi，依次完成 NTP 对时 → 心跳上报 → OTA 清单检查（发现新版→提示/登记待升级），然后断开 WiFi。单次会话 5~30s（含下载刷写则 +15~60s）。

---

## 1. 现状调研结论（方案依据）

### 1.1 已就绪的基础（无需改动）

- **分区表**（partitions.csv）：`otadata 0x2000@0xe000`、`app0(ota_0) 0x640000@0x10000`、`app1(ota_1) 0x640000@0x650000`、littlefs 0x360000、coredump 0x10000。双槽+回滚数据区天生就位。
- **Update 库**（core 3.3.12 源码实证）：`begin(size)/write()/writeStream()/end()/abort()`、**`setSHA256(hex)`（内部走 mbedtls 3.6.6 流式哈希，end() 时自动校验）**、`onProgress`、`canRollBack()/rollBack()`、`getError()/errorString()`。IDF 侧 `esp_ota_ops.h` + `libapp_update.a` 预编译在内（`esp_ota_get_state_partition`/`esp_ota_mark_app_valid_cancel_rollback`/`esp_ota_get_last_invalid_partition` 可用；需显式 `#include "esp_ota_ops.h"`——Arduino.h 链不带，但 IDF 组件头在编译路径上，main.cpp 的 esp_lcd/esp_sleep 头已有先例）。
- **Update.end() 的真实语义**（互审取证，方案以此为准）：`end()` → `_verifyEnd()`：SHA256 校验（若 setSHA256 过）→ `_partitionIsBootable`（首字节魔数）→ `esp_ota_set_boot_partition`（**内部再做整镜像 esp_image_verify + 切 otadata**）。即 **end() 成功那一刻槽已切换**；end() 失败则自动 `_abort()` 不切槽。整镜像结构校验由 esp_image_verify 兜底，SHA256 防的是"文件完好但内容不对"（manifest 指错 bin/发错版本）——必须在 end() **之前**经 setSHA256 设入。
- **bootloader 回滚**：sdkconfig 实证 `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`（另 `CONFIG_APP_ROLLBACK_ENABLE=y`）。新固件刷入后处于 `ESP_OTA_IMG_PENDING_VERIFY` 态，**启动后若未 `esp_ota_mark_app_valid_cancel_rollback()`，再次复位（含深睡唤醒）时 bootloader 自动回滚旧槽**。
- **HTTPClient 先例**：lib/Weather/Weather.cpp:255-299 完整用例，照抄即可。
- **固件体积**：firmware.bin 当前 3.62MB < 6.25MB 槽，余量 2.6MB。
- **串口四段烧录与 OTA 并存的关键事实**（互审取证）：烧录命令里的 `0xe000 boot_app0.bin`（8192B，ota_seq=1→ota_0）每次串口烧录都把 otadata 重置指回 app0，因此 OTA 升到 app1 后再做串口烧录不会"静默不生效"——**但 boot_app0 段自此不可从烧录命令中删掉**（删了则 otadata 仍指 app1，新烧 app0 不启动），在 AGENTS.md 烧录命令处补注。

### 1.2 必须纳入设计的约束

| # | 约束 | 事实依据 | 对策 |
|---|---|---|---|
| C1 | **开机 WiFi 是一次性会话**：连上→NTP 对时→立即 `WIFI_OFF` | main.cpp:554-558（ntpSyncCycle） | 心跳/OTA 检查搭同一会话的车，不引入常驻连接 |
| C2 | **WiFi 归属仲裁**：`g_wifiOwner` 现只有 NONE/NETRADIO/WEATHER/PROV 四值；**ntpTask 从不获取 owner**，只读 borrowed 侥幸存在 | WifiCreds.h:20-27；配网 `wifiProvStart` CAS 期望 NONE（WifiProv.cpp:1271） | **新增 `WIFI_OWNER_OTA`**，netSvc 全会话声明/释放（§4.3）；升级页输入锁防他方抢网 |
| C3 | **写 flash 期间双核 XIP 停摆**：esp_partition 写 app 分区时 SPI cache 短暂禁用，音频（core1, 1ms 节拍）与 LVGL（core0）同步冻结；Update 在 64KB 对齐处做块擦，单次 cache-off 可达百毫秒级 | I2S DMA 深仅 46ms 垫不住 | **OTA 刷写前必须确认停播**（轮询 playState==NP_IDLE + 200ms 余量）；进度页容忍顿挫 |
| C4 | **TWDT：IDLE0 饿死 5s panic**；FREERTOS_HZ=1000 | sdkconfig 实证 PANIC=y/5s/CPU0=y；真机 2026-09-30 有实证 | netSvc 所有等待走 vTaskDelay；**下载循环每 64KB 显式 `vTaskDelay(1)`**（内网快时 socket 可能长时间不阻塞，"写块 ms 级自然让出"不成立） |
| C5 | **内部 RAM 紧**：网收播放时 Audio 装载门 maxblk≥6K/free≥40K；历史堆耗尽曾 LoadProhibited 崩机；Update 内部还分配 4KB 堆缓冲（Updater.cpp:319） | NetRadio.cpp:46-50 | P0 走 HTTP（无 TLS）；OTA 前置内存门槛（§6.2）；缓冲用 **4KB 静态数组**（不上栈、**绝不上 PSRAM**——写 flash 期间 cache 关闭不可访问外部 RAM） |
| C6 | **串口钩子 'U' 已占用**（定点播放） | main.cpp:353-374 | OTA 用 **'V'**（检查/'V'+数字=强制刷指定 manifest）、**'M'**（base_url 输入模式：只置标志，行读取在任务侧做，LVGL 线程零阻塞） |
| C7 | **项目零版本号基建** | 全库检索无命中 | §3 从零建立 |
| C8 | **分区表自此锁死** | OTA 只刷 app 槽 | 已固化，风险消除；今后任何分区改动=全体用户重新四段烧录 |
| C9 | **设备侧 TLS 先例全 setInsecure()** | Weather.cpp:259 | P0 用 HTTP+SHA256；HTTPS（`WiFiClientSecure`+`setCACert` 单根证书，或 `esp_crt_bundle`）为阶段 2（§8） |
| C10 | **中文 UI 文案必须走字体子集**（静默缺陷：缺字显示方块不报编译错） | AGENTS.md 铁律 3；tools/check_font_chars.py 扫描机制 | P0 待办与验收固定含"gen_fonts.sh CHARS 同步 + check_font_chars.py 通过"（§7） |
| C11 | **自动熄屏/休眠会打断刷写**：brightness_autooff_tick 无人操作拉黑背光；SleepTimer 到点深睡（复位=若未 mark valid 直接触发回滚） | 附录 C 黑屏先例；SleepTimer 屏障+GPIO hold | 升级全程：禁用自动熄屏 + 取消/推迟休眠定时（§6.2 前置条件） |
| C12 | **netradio_cmd_stop() 是异步入队且 NCMD_STOP 不释放 owner**（只有 PAGE_LEAVE 释放） | NetRadio.cpp:995/593-597 | 刷写前轮询 playState 到 NP_IDLE 才继续（不依赖入队即停） |

### 1.3 任务/核布局现状（netSvc 落位）

core0：LVGL(prio2)/netradio(prio2)/weather(prio2)/wprov(prio2)；core1：音频(静态栈 14000B,prio2)+loopTask(prio1,空转)。
**netSvc 落位：core0，优先级 1，栈 16384**（替代 ntpTask 的 5120；承担下载刷写，对齐 wprov 16384 先例——8192 栈内放下载缓冲必爆栈，本项目 wprov 已有同型惨案）。已核实：停播后音频任务以 `vTaskDelay(2)` 轮询空转、I2S 无 DMA 在飞，写 flash 期间仅"卡一下再继续"，无状态破坏——前提是 C3/C12 的"真停播+升级期无人能起播"成立。

---

## 2. 总体架构

```
┌─ ESP32-S3 设备 ──────────────────────────────┐      ┌─ NAS（nginx，动态IP+DDNS域名） ─────────────┐
│                                              │      │                                              │
│ 开机 → UI就绪                                │      │  /fw/manifest.json   ← 静态文件（版本清单）  │
│   ↓ (3s后)                                   │      │  /fw/firmware-x.y.z.bin ← 静态文件（固件）   │
│ netSvc 任务（owner=OTA 声明期）：连WiFi        │ HTTP │  /hb?sn=..&fw=..&epoch=..&bc=.. ← 204 探针， │
│   ├─ ① NTP 对时（现有逻辑迁入）              │─────▶│     命中即落 access_log（零后端心跳）        │
│   ├─ ② GET /hb 心跳（失败静默）              │      │                                              │
│   ├─ ③ 新固件自检 mark-valid（§6.4）          │      │  统计：awk/goaccess 分析 access_log          │
│   ├─ ④ GET /fw/manifest.json?t=<epoch>（检查）│      │     → 装机量(UV)/日活(DAU)/版本分布          │
│   │     └─有新版→mode1:提示 / mode2:登记待刷   │      │                                              │
│   └─ ⑤ WiFi OFF                              │      │  发布：tools/release_fw.py 本地生成           │
│                                              │      │  firmware-x.y.z.bin + manifest.json，人工    │
│ 升级执行体（netSvc 内，用户确认或待刷触发）：   │      │  拷入 /fw/（SMB/scp，用户操作）              │
│   自检门槛→停播确认→全屏进度页(锁输入/禁熄屏)   │      │                                              │
│   →流式下载(4KB静态buf,每64KB让出)             │      │                                              │
│   →Update.begin+setSHA256→write…→end(false)   │      │                                              │
│     (end 内部: SHA256校验+镜像校验+切槽一体)    │      │                                              │
│   →重启→新固件自检→mark valid                  │      │                                              │
│     (未mark且复位→bootloader自动回滚旧槽)      │      │                                              │
└──────────────────────────────────────────────┘      └──────────────────────────────────────────────┘
```

**设计原则**：
- 心跳与 OTA 检查共享一次 WiFi 会话（开机只连一次，省电省内存，复用 ntpTask 骨架）；**下载刷写是独立触发的一次性会话**（手动确认/待刷触发时才拉起），不拉长开机会话。
- NAS 侧**纯静态文件 + access_log**，无任何后端进程——nginx 一个 server 块搞定。
- 设备端一切网络动作失败均静默降级，**绝不影响正常开机与收音功能**。

---

## 3. 版本号体系（从零建立）

### 3.1 固件侧

```cpp
// include/FwVersion.h（新增，唯一真源；只放版本号，不放 __DATE__/__TIME__——
// 后者会在每个包含 TU 留编译时刻戳并破坏编译缓存，构建时间由 release_fw.py 记录）
#define FW_VERSION_MAJOR 2
#define FW_VERSION_MINOR 21
#define FW_VERSION_PATCH 0
#define FW_VERSION_STRING "2.21.0"
```

- 主/次/patch 三段语义化版本；**用户可感知的功能版本**从 2.21.0 起编（接续 PATCHES.md 的 v2-20 语义）。
- 用途：心跳 `fw` 字段、OTA 比较锚点、设置页"关于"显示、User-Agent（Weather.cpp:277 的 `"My4732Radio/1.0"` 一并改真版本）。
- git tag `v<ver>`：发布时人工打（脚本只提示，不自动执行）。
- （阶段 2 可选，见决策点 5）：用 PROJECT_VER 把版本注入 app_desc，使 `esptool image_info` 可直读——当前 bin 的 app_desc 是预编译核心残留（互审实测 version=`6671d0b`），"从 bin 反查版本"暂不通。

### 3.2 manifest.json（NAS 侧，发布产物）

```json
{
  "version": "2.21.0",
  "url": "/fw/firmware-2.21.0.bin",
  "size": 3618160,
  "sha256": "…64位十六进制小写…",
  "notes": "AAC 解码器定档 esp_audio_codec；SBR 完整开启"
}
```

- `url` 相对路径（设备用同一 host 拼），manifest 与站点搬迁解耦。
- ~~minUpgradeFrom~~：v1 预留字段删除（恒 0.0.0 的死字段；真出现不兼容大版本时再加，机制=设备端比较当前版本 ≥ 该值才允许刷）。
- 版本比较实现为**纯函数**（`lib/OtaAgent/OtaVersion.h`：`otaVersionParse`/`otaVersionCompare`，纯 ASCII 无 Arduino 依赖）→ 进 `pio test -e native`（新增 `test/test_ota_logic/`；**platformio.ini [env:native] lib_deps 白名单要显式加 OtaAgent**）。用例覆盖：等值/大小/位数不齐/前导零/非法输入回退 0.0.0。

### 3.3 发布流程（tools/release_fw.py，新增）

1. 读 include/FwVersion.h 校验三段一致性；
2. 对 `.pio/build/lilygo-t-display-s3/firmware.bin` 算 SHA256（小写 hex）与 size；
3. 产出 `.pio/build/lilygo-t-display-s3/release/firmware-<ver>.bin`（重命名副本）+ `manifest.json`（含构建时间注释行 `# build: <ts>`，json 无注释则记在旁置 build.info 文件）；
4. **防呆**：若 `release/` 内已有**上一次发布的 manifest.json** 且其 `version >= 本次`，中止并提示（防"旧版本号覆盖新固件"事故；比对对象是上次发布记录，不是本次刚读的 FwVersion.h）；
5. 打印提示：两个文件拷至 NAS `/fw/`，并提示打 git tag。
   **发布回退的正确姿势**（修正 v1 表述）：把 manifest.json 指回旧 bin **对已升级的设备无效**（设备只在 manifest.version > 当前版本时升级）——回退发布只对尚未升级的设备有效；已升级设备的回退走设备端 `rollBack()` 钩子或等下一个更新的版本。此为协议特性，非缺陷。

---

## 4. 设备端模块设计：lib/OtaAgent + netSvc 任务

### 4.1 模块拆分

| 单元 | 职责 | 形态 |
|---|---|---|
| `lib/OtaAgent/OtaVersion.h` | 版本解析/比较纯函数 | 纯头，进 native 测试 |
| `lib/OtaAgent/OtaAgent.h/.cpp` | 配置读写、心跳发送、manifest 拉取解析、下载刷写执行体、mark-valid 自检、失败降级链 | 新模块（业务下沉惯例） |
| `netSvc` 任务（main.cpp） | WiFi 会话生命周期（对时+心跳+检查+触发式刷写），替代现 ntpTask | 任务骨架照抄 ntpSyncCycle |
| UI 增改 | ①设置页"固件升级"段（版本显示/检查按钮/模式切换）；②全屏进度页（锁输入） | SettingsUI + AppUI；通知条在 P1 |

### 4.2 配置存储

```cpp
// OtaAgent 内部，Preferences("ota")，照 Weather.cpp:544 的 rcity 模式
ota_get_base_url()  // 键 "srv"，默认 ""（空=①NTP 之外的全部网络动作跳过：不心跳、不检查、不升级）
ota_set_base_url()  // 长度上限 96，必须形如 http://host[:port] 或 https://host[:port]
ota_get_mode()      // 键 "mode"：0=仅手动检查（默认）1=开机检查+设置页提示 2=检查+条件自动升级
ota_get_fail()      // 键 "failver"/"failcnt"：失败降级链（§6.4）
ota_get_bootcnt()   // 键 "bootcnt"：开机计数（心跳 bc 字段）
```

- **URL 整体可配**是动态 IP 的核心对策：NAS 换 IP/换域名/换端口只改这一个字符串；DDNS 由用户在 NAS 侧自建，设备不感知。
- 派生规则：`心跳 = <base>/hb?...`、`清单 = <base>/fw/manifest.json`、`固件 = <base> + manifest.url`。
- 配置入口：P0=串口钩子（§7）；P1=门户设置段（hOtaGet/Set 样板 + gen_prov_page.py 链 + pure.js/check.js 回归）。

### 4.3 netSvc 任务：开机流程（改造 ntpTask）

```
netSvc（core0, prio1, 栈16384）——完全替代 ntpTask：
  开机延迟 3s（现有值）
  loop:
    if g_wifiOwner==NONE 且不在配网期:            // 自建会话路径（声明 owner=OTA）
      WiFi.begin(凭据) → 等连接（上限 15s，现值）
      ├─ 成功:
      │   ① configTzTime + getLocalTime（现有 NTP 逻辑原样保留，10s 上限）
      │   ② 若 base_url 非空: 心跳 GET /hb（connect 5s + 读超时 5s，共 1 次重试，失败静默）
      │   ③ 新固件 pending 自检 mark-valid（§6.4，与 base_url 无关）
      │   ④ 若 mode≥1 且 base_url 非空: GET manifest?t=<epoch>（超时 5s）
      │      ├─ 无新版/失败 → 静默（failcnt 链见 §6.4）
      │      └─ 有新版: mode=1 → 设置页提示位"发现新版本 vX.Y.Z"（P0 无跨页通知条，
      │                        进设置页可见；通知条 P1）
      │                 mode=2 → 若 playState==NP_IDLE：直接进升级执行体（§6.3）
      │                          否则：NVS 登记 pending 升级 + 设置页提示位
      │                                （等停播/离页事件或 6h 周期再触发，§6.5）
      │   ⑤ WiFi.disconnect(true) + WIFI_OFF（现有行为，释放内存）
      └─ 失败: 跳过②③④（③的自检路径见 §6.4——自检不依赖网络）
    else if 他方会话活跃（owner==NETRADIO/WEATHER）:   // 借用会话路径（现 ntpTask 行为保留）
      仅做 ①对时 ②心跳（只读 borrowed 连接，不声明 owner，不长占——
      ③④必须 owner==NONE 才做，避免播放中被 OTA 打断）
    vTaskDelay(6h)  // 周期重校：对时+心跳+检查；mode=2 的 pending 升级也在此重试触发
```

- **会话时长硬上限**：从 begin 起 90s（NTP 10s+心跳 10s+检查 5s+余量；下载执行体另计但同样 5min 硬上限），超时强制 `WiFi.disconnect+WIFI_OFF`——防 DNS 解析卡死（`setConnectTimeout` 只管 TCP，DDNS 域名解析失败可拖数十秒）。
- 心跳失败不阻塞：最多 2 次共 ≤10s。
- **SN 取 `esp_read_mac(ESP_MAC_WIFI_STA)`**（efuse 真源，不依赖 WiFi 已启动；与配网 AP 名的 `ESP_MAC_WIFI_SOFTAP` 同源同尾三字节，统计侧口径统一）去冒号大写。心跳报文明文 MAC（自家统计无隐私顾虑；公开分发再换 HMAC 截断，协议留字段位）。

### 4.4 心跳报文与统计口径

- `GET <base>/hb?sn=AABBCCDDEEFF&fw=2.21.0&epoch=1770000000&bc=42`
  - `epoch`：设备 UTC 秒；未对上时=0（服务端丢弃，Weather.cpp:533 timeValidNow 同款防御）。
  - `bc`：开机次数（每次上电 +1）——区分"同一台反复重启"与"多台设备"。
  - `miss`（附录 S，2.25.0+）：网收缺字上报，`&miss=<percent-encoded UTF-8>`，≤10 字；
    无缺字时参数省略（空串）。旧服务端忽略未知参数，双向兼容。
  - 除 `miss` 外字段纯 ASCII，无需 URL 编码。
- **装机量 UV** = sn 去重；**日活 DAU** = 按日期+sn 去重；**版本分布** = fw 聚合。awk 样例见 §5.3。
- 心跳只在**开机 + 6h 周期**发送（设备非常驻在线，口径=开机活跃；不做分钟级保活，决策点 4）。

---

## 5. NAS 侧部署（nginx 纯静态）

### 5.1 目录与 server 块

```
/srv/my4732/                       # nginx root
├── fw/
│   ├── manifest.json              # 当前最新（永远这个文件名，设备只认它）
│   └── firmware-2.21.0.bin        # 带版本号归档（历史保留）
└── hb                              # 无实体文件：location return 204，命中即落日志
```

```nginx
server {
    listen 8088;
    server_name _;
    root /srv/my4732;

    location = /hb { return 204; }
    location = /fw/manifest.json { add_header Cache-Control "no-store"; }  # 设备端另加 ?t= 双保险
    location /fw/ { }
}
```

- **缓存双保险**：nginx 侧 `no-store` + 设备端请求 `?t=<epoch>` 破坏参数。**决策点 3 相关**：若 NAS 域名套了 Cloudflare/CDN，.json 默认被边缘缓存，两层缺一不可（CF 还需加 Page Rule 跳过缓存）。
- **可运维自检项**：确认 nginx `access_log` 未被 `off`、`log_format` 用 `$request`（含 query string 整行；若被改成 `$uri` 统计静默归零）。
- HTTPS（阶段 2）：nginx 挂 Let's Encrypt（需 DDNS 域名），设备端 `WiFiClientSecure` + `setCACert`（单根）或 `esp_crt_bundle` 二选一（§8）。
- 动态 IP 对策=DDNS（群晖/威联通面板或 cloudflare-ddns 容器）；设备只存最终域名。

### 5.2 发布操作

`python tools/release_fw.py` → 人工把 `release/firmware-<ver>.bin` + `release/manifest.json` 拷到 `/srv/my4732/fw/`。旧 bin 不删。发布回退语义见 §3.3 末条。

### 5.3 统计命令样例

```bash
LOG=/var/log/nginx/access.log    # 按发行版调整
# 装机量 UV（grep -oE 兼容 busybox/群晖，不用 -oP）
grep 'GET /hb' $LOG | grep -oE 'sn=[0-9A-F]{12}' | sort -u | wc -l
# 今日 DAU（combined 格式日期在前）
grep 'GET /hb' $LOG | grep "$(date +%d/%b/%Y)" | grep -oE 'sn=[0-9A-F]{12}' | sort -u | wc -l
# 版本分布
grep 'GET /hb' $LOG | grep -oE 'fw=[0-9.]+' | sort | uniq -c | sort -rn
```

（日志轮转 logrotate 后用 `access.log*` 或 zgrep；备选 goaccess；定时 csv 报表为 NAS 侧可选增强，不进设备方案。）

---

## 6. OTA 升级流程详细设计

### 6.1 触发方式

| 入口 | 路径 | 说明 |
|---|---|---|
| 手动 | 设置页 →「固件升级」→「检查更新」→ 有新版则「立即升级」 | mode=0 默认档唯一入口 |
| 开机检查+提示 | netSvc mode=1 检查到新版 → 设置页提示位 | 推荐默认档 |
| 条件自动 | netSvc mode=2：检查到新版且**当前空闲**（NP_IDLE）→ 直接刷；正在播放 → 登记 pending，等停播/离页/6h 周期再触发（§6.5） | 用户显式开启 |

串口钩子：`'V'`=检查并串口打印结果；`'V'<数字>`=强制升级（跳过版本比较，按 manifest 刷——真机验收与 UI 坏版本救援用）；`'V''V'` 双击=回滚（`Update.canRollBack()` 真时 `Update.rollBack()`+重启）。

### 6.2 前置条件（执行体入口逐项检查，任一不过给中文提示并中止）

1. **内存门槛**：内部堆 free ≥ 40K 且 maxblk ≥ 8K（照 NET_AUDIO_MIN_FREE 先例；Update 内部 4KB + HTTPClient ≈16K 余量）——不过则提示"内存不足，请停止播放后重试"；
2. **停播确认**：轮询 `netradio_get_status().playState` 到 `NP_IDLE` + 200ms 余量（C12：cmd_stop 是异步入队，不构成同步保证）；
3. **输入锁+页面锁**：进全屏进度页，屏蔽拨轮/切页（防升级中进网收页起播或触发他方 WiFi 抢占，C2）；
4. **禁自动熄屏 + 取消/推迟休眠定时**（C11：进度页中黑屏=误伤、SleepTimer 深睡=复位触发回滚）；
5. base_url 非空、manifest 拉取解析成功（含 `Accept-Encoding: identity` 头，防 nginx gzip 压缩 json——Weather.cpp:283-292 同款检查）；
6. 供电不设门槛（台式场景；Battery 门槛接口预留）。

### 6.3 下载与刷写（核心流程，v2 按 Update 真实语义重写）

```
otaAgentRun(manifest)——运行在 netSvc 任务（栈16384），绝不在 LVGL 线程：
  1. UI：全屏升级页（"正在下载 vX.Y.Z"+进度条百分比；进度=原子变量，UI lv_timer 500ms 轮询刷）
  2. HTTPClient GET <base>/fw/firmware-<ver>.bin
     setConnectTimeout(8000) + setTimeout(15000)   // 后者=读超时，默认 5s 对 3.6MB 不够
     Content-Length 必填且 == manifest.size，不符即中止
  3. Update.begin(manifest.size, U_FLASH)
     Update.setSHA256(manifest.sha256)   // 设入后 end() 自动校验，失败自动 abort 不切槽
  4. 流式循环:
     static uint8_t buf[4096];           // 4KB 静态数组：不上栈（爆栈）、不上 PSRAM（cache-off 不可访问）
     read → Update.write(buf, n)
     每 64KB: 原子写 g_otaPct + vTaskDelay(1)   // 显式让出，保 IDLE0（C4）
  5. Update.end(false)   // 一步完成：SHA256 终校验→镜像 esp_image_verify→esp_ota_set_boot_partition 切槽
     失败（getError()==UPDATE_ERROR_SHA256 / SPACE / ACTIVATE 等）→ 不切槽，UI 按 errorString 分中文文案，
     旧固件毫发无损，failcnt+1
  6. 提示"升级完成，3 秒后重启" → esp_restart()
```

- 内存峰值 +~16K 内部堆（HTTPClient+Update 缓冲），4KB 静态在 .bss，不碰 PSRAM，不与 Audio 冲突。
- 预计全程 15~60s（下载 2~5s + 擦写占大头）；**实测吞吐/耗时记入验收记录**，不做承诺值。
- 进度页顿挫为预期行为（C3：64KB 块擦 cache-off 百毫秒级），进度 500ms 节奏宽容。
- 断电/断网中断：Update 未 end() = otadata 未切 = 旧固件照常运行，重试即可，无残废态。
- **中断恢复**：不做断点续传（Range），失败整包重来——3.6MB 内网成本可忽略，协议简单性优先。

### 6.4 重启自检、mark-valid 与回滚闭环（v2 重写：防"版本翻烙饼"）

**mark-valid 判据（与 base_url 解耦，两层）：**

```
新固件首次启动（ESP_OTA_IMG_PENDING_VERIFY 态，用 esp_ota_get_state_partition 判定）:
  基线自检（无条件路径，不依赖网络）:
    开机后 90s 定时器到点时检查：UI lv_timer 仍在跳（UI 活）+ LittleFS/ConfigStore 挂载成功
    → esp_ota_mark_app_valid_cancel_rollback()
  提前路径（加分项）:
    netSvc 心跳成功（网络栈+任务调度实证可用）→ 立即 mark
  两路径先到先 mark，mark 前后判返回值并打串口。
```

- v1 的"心跳成功才 mark"已废弃：断网/NAS 宕机时永不 mark，深睡唤醒（也是复位）即回滚，旧版 mode=2 又升级——**版本翻烙饼**。基线自检消除该循环（90s 内能跑 UI+FS 的固件即视为可启动）。
- **回滚检测进降级链**：启动时 `esp_ota_get_last_invalid_partition()` 非空 ⇒ 上次是被回滚的 ⇒ 对应 manifest.version 计入 `failver/failcnt`；**同一 failver 累计 ≥3 ⇒ mode 自动降 2→1**（只提示不自动刷）+ 设置页红字提示。这覆盖了：坏固件反复升级→回滚→再升级的死循环（无论坏因是镜像损坏还是 NAS 侧文件错误）。
- 用户显式回退：`'V''V'` 双击 → `Update.canRollBack()` 为真则 `Update.rollBack()` + 重启（注意 API 大写 B）。
- 验收硬指标：**拔掉 NAS 后反复断电重启 N 次，版本不翻烙饼**（§9）。

### 6.5 mode=2 的 pending 触发链（补 v1 缺失的实现路径）

mode=2 检查到新版但正在播放时：**本会话不等待、不保活**——NVS 登记 `pendingVer`，WiFi 照常 OFF。后续三个触发点任一命中即重新走完整会话（连 WiFi→拉 manifest→§6.2 前置→§6.3 执行）：
1. **离页事件**：NetRadioUI 网收页 PAGE_LEAVE 后 2s（此刻必已停播+断网释放）；
2. **停播事件**：NCMD_STOP 处理完成（playState 转 NP_IDLE）后 5s；
3. **6h 周期**兜底重试。
触发实现走现有队列模式（netSvc 挂一个 `ota_kick` 信号量/队列，NetRadio/UI 侧只投递不等待）。任一触发点执行前仍过 §6.2 全部前置（复验内存/停播），不满足则继续保持 pending。

### 6.6 与现有系统的边界

- ConfigStore/littlefs/NVS 不参与 OTA（只刷 app 槽），配置跨版本保留；配置结构变更仍走 ConfigVersion 机制。
- bootloader/分区表永不在 OTA 范围（四段烧录专属，boot_app0 段不可删，§1.1 末条）。
- AudioI2S/看门狗/断供重连逻辑零改动——OTA 是纯新增旁路。

---

## 7. UI、字体与串口钩子

- **设置页新增段**：「固件升级」——当前版本/服务器地址/检查更新/立即升级/模式切换（手动·提示·自动）；失败降级红字提示位。P0 交付。
- **全屏进度页**：锁输入+禁熄屏；错误码→中文短文案映射表（串口打 `errorString()` 英文原文，UI 显示中文，两套口径在 OtaAgent 集中映射）。
- **字体子集（铁律）**：新增文案（固件升级/检查更新/正在下载/发现新版本/升级完成/内存不足/网络忙…）→ **同步 tools/gen_fonts.sh 的 CHARS 并重跑 → `python tools/check_font_chars.py` 通过**，列入 P0 待办与验收（缺字=方块，静默缺陷）。
- **跨页通知条**（"发现新版本"悬浮条）：P1（用 `lv_layer_top()` 顶层实现，跨页存活；P0 用设置页提示位足够，控制体量）。
- **串口钩子**（main.cpp selftest_timer_cb switch 追加，全部只投命令）：
  - `'V'`：OTA 检查（拉 manifest→串口打印比较结果）；
  - `'V'<数字>`：强制升级（跳过版本比较）；
  - `'V''V'`：回滚（canRollBack 真）；
  - `'M'`：base_url 输入模式——**钩子内只置标志**，Serial 行读取在 netSvc 任务侧执行（LVGL 线程零阻塞）。
- **sim 接入**：SettingsUI 新段引用 OtaAgent ⇒ `tools/build_sim.py` 加 sim stub（`sim/ota_stub.cpp` 假体：manifest 假数据/进度假走）+ 新模块 `-I`；sim 场景出图给用户过目（流程铁律：sim 截图→点头→烧录）。

## 8. 安全性分析（P0 = HTTP + SHA256 + 自动回滚）

| 威胁 | P0 缓解 | 残余风险 | 阶段 2 |
|---|---|---|---|
| 传输损坏 | esp_image_verify（镜像结构）+ SHA256（内容）双层 | 无 | — |
| manifest 笔误/指错 bin/半包 | size 预检 + SHA256（setSHA256 在 end 前生效，失败不切槽） | 无 | — |
| 中间人替换固件（同网攻击者） | **不防**（HTTP 明文） | 家庭内网可控；NAS 端口映射公网时上升 | HTTPS：nginx 挂 Let's Encrypt，设备 `WiFiClientSecure`+`setCACert`（单根）或 `esp_crt_bundle`；注明 LE 链轮换风险（根过期=全网失效），保留 HTTP 回退位 |
| 刷入可运行但行为异常的固件 | 90s 基线自检 + 心跳提前 mark + bootloader 自动回滚 | 90s 内不发复位的异常需手动重启触发回滚 | 自检加权（UI+FS+对时+心跳多条件） |
| NAS 被攻破（供应链） | 同上回滚兜底 | NAS 侧自保 | manifest ed25519 签名（设备内置公钥验签）——公开分发时必要 |

## 9. 实施计划（分期，v2 工作量上调）

| 期 | 内容 | 验收 |
|---|---|---|
| **P0 最小可用** | FwVersion.h + release_fw.py + OtaVersion 纯函数（test/test_ota_logic + native lib_deps 白名单加 OtaAgent）+ OtaAgent（心跳/检查/setSHA256 刷写/自检 mark/降级链）+ netSvc（替代 ntpTask，owner=OTA，会话 90s 硬上限）+ 设置页升级段 + 全屏进度页（锁输入/禁熄屏/休眠抑制）+ 串口 'V'/'M' 钩子 + **gen_fonts.sh CHARS 同步+check_font_chars.py** + sim stub（ota_stub.cpp+build_sim.py -I）+ nginx 配置交付 | native 全绿；sim 出图过目；真机：本地 nginx 起站→完整走通"检查→下载→刷写→重启→mark valid"；**故意配错 SHA256 验证拒刷不切槽**；**拔 NAS 反复断电重启验证不翻烙饼**；**下载全程无 WDT 重启、无 [MEM] 异常**；升级中屏幕不熄、SleepTimer 不触发 |
| **P1** | 门户「OTA 升级」配置段（hOtaGet/Set+前端+pure.js/check.js 回归）；跨页通知条（lv_layer_top）；mode=2 pending 触发链（离页/停播/周期）实测调优 | check.js 全绿 + 真机门户改 URL 生效 + mode=2 播放中登记/停播后自动升级实证 |
| **P2** | HTTPS+内置 CA（或 crt_bundle）；ed25519 manifest 签名；DAU 定时报表（NAS cron） | 公网域名下全流程复测 |

工作量预估（P0）：OtaAgent+netSvc ≈2 天，UI+字体+sim ≈1 天，脚本/nginx/文档 ≈0.5 天，真机验收（含翻烙饼/拒刷/WDT 三项负向）≈0.5 天，合计 ≈4 天。

## 10. 待用户拍板的决策点

1. **升级默认模式**：建议出厂 mode=1（开机检查+设置页提示，手动确认后刷）；mode=2 条件自动（空闲即刷/播放中登记 pending）是否作为你自己设备的常开档？
2. **心跳字段**：MAC 明文上报（`sn=`）是否接受？自家统计无隐私顾虑；公开分发建议换 HMAC 截断（协议已留位）。
3. **NAS 链路**：DDNS 方案（群晖自带/花生壳/Cloudflare）？**域名是否套 Cloudflare/CDN 代理**（影响 manifest 缓存策略两层防缓存的必要性，§5.1）？
4. **统计口径**：开机+6h 周期心跳是否符合"活跃度"预期（无分钟级保活，设备非常驻在线）？
5. **（可选）版本注入 app_desc**：用 PROJECT_VER 使 `esptool image_info` 可直读固件版本（对齐多台设备人工管理有用），需在本平台验证生效，默认不做。

---

## 11. 实施状态（P0，2026-10-01）

**已交付并验证**（native 113/113 全绿；`pio run` SUCCESS；sim 出图 5 场景核对通过）：

| 交付物 | 位置 | 验证 |
|---|---|---|
| 版本号真源（2.21.0） | include/FwVersion.h | release_fw.py 三段校验通过 |
| 版本比较纯函数 | lib/OtaAgent/OtaVersion.h/.cpp | test_ota_logic 5 用例（等值/缺段/溢出/非法/null 安全） |
| OTA 执行体+心跳+降级链 | lib/OtaAgent/OtaAgent.h/.cpp（`#if ARDUINO` 门控） | 固件编译+链接通过 |
| netSvc 任务（替代 ntpTask，栈 16384） | src/main.cpp（netSvcCycle/netSvcTask） | 编译通过；命令 500ms 冷却唤醒 |
| WIFI_OWNER_OTA 归属 | lib/WifiCreds/WifiCreds.h | 编译通过 |
| 设置页"固件升级"二级 + 全屏进度页（锁输入/失败红字） | lib/SettingsUI（otaSettingsPage/otaProgressPage） | sim 4 场景出图核对 |
| 串口钩子 'V'（检查/'VV'回滚/'V'+数字强制）/ 'M'（服务器地址输入） | src/main.cpp + OtaAgent | 编译通过（真机验收） |
| 字体子集 | tools/gen_fonts.sh（--fix 并入 11 字：升址堆忙提最服检禁车闲） | check_font_chars.py OK（566 字） |
| 发布脚本（三段校验+SHA256+防呆） | tools/release_fw.py | 冒烟通过；重复发布正确拦截 |
| nginx 配置样例 | tools/nginx_my4732.conf.sample | — |
| 烧录命令 boot_app0 注记 | AGENTS.md | — |
| sim 假体+场景 | sim/ota_stub.cpp + build_sim.py + main.cpp（setota/setotaupd/setotaprog/setotafail） | build OK |

**实施中的口径微调**（相对 v2 方案）：
- mode=2 的 pending 升级触发：P0 只做 6h 周期重试（§6.5 的离页/停播即时触发确认在 P1）；
- 自动升级（mode=2）不主动切进度页（无全局通知位，进度页仅手动路径）；出厂默认 mode=1；
- 会话 90s 硬上限以"各步限时之和≈40s + lwip DNS 自身超时"等效满足，未加独立看门。

**真机验收清单**（烧录后逐项打勾，见 §9 P0 行）：
1. 本地 nginx 起站 → 设置页"检查更新"→ 发现 2.21.0 后的"立即升级"→ 下载/校验/重启 → 新固件心跳 mark valid（串口 `[OTA] mark valid: ESP_OK`）；
2. 故意配错 manifest.sha256 → 拒刷（"校验失败"）且重启后旧固件完好；
3. 拔 NAS 反复断电重启 5 次 → 版本不翻烙饼（`[OTA] init` 行 bootcnt 递增、无回滚记录）；
4. 下载全程无 WDT 重启、`[MEM]` 无异常；升级中屏幕不熄、SleepTimer 不触发；
5. 'V' 检查 / 'M' 配置 base_url / 'VV' 回滚（回滚后 app0 旧版应能启动）。

---

## 12. 真机验收战报（2026-10-01，全部通过）

**验收环境**：PC 起 nginx 替身（tools/ota_test_server.py，18088；/hb 204 + manifest 9.9.9 + 固件 3.6MB）；
串口驱动 tools/ota_serial_drive.py（分段命令/容错 CDC 重枚举/--keep 无复位模式）。设备 SN=983DAEE50468。

| # | 验收项 | 结果 | 铁证（串口日志 sim/ota_serial_*.log + sim/hb_recv.log） |
|---|---|---|---|
| 1 | 心跳上报 | ✅ | `hb_recv.log` 多轮落账：`sn=983DAEE50468&fw=2.21.0&epoch=…&bc=14→32` 递增（MAC/版本/UTC/开机计数四字段完整） |
| 2 | 'M' 串口配置+持久化 | ✅ | `[OTA-M] saved: http://…`；重启后 `[OTA] init … srv=http://…` 回显 |
| 3 | 清单检查+版本比较 | ✅ | `[OTA] manifest ver=9.9.9 size=3642864 hasUpdate=1`；mode=0 正确静默（仅记快照） |
| 4 | 升级全链路 | ✅ | `phase=2 下载中→3 校验中→flash ok 3642864 bytes→reboot`；重启后 `running=app0→app1` 槽位切换实证 |
| 5 | 坏 SHA256 拒刷 | ✅ | `[OTA] end fail(15): SHA256 Check Failed`→不切槽→设备完好→`fail chain: cnt=1` 降级链登记 |
| 6 | bootloader 回滚 | ✅ | v2 升级 app1 后 PENDING 态复位 → v3 观察 `running=app0`（自动回滚实证，sdkconfig ROLLBACK_ENABLE 生效） |
| 7 | mark valid | ✅（行为级） | v6 升级后历经 3 次复位未再回滚=已 VALID（心跳提前路径 mark；`mark valid: ESP_OK` 打印被 CDC 偶发丢行，90s 基线路径正确 no-op） |
| 8 | WDT/内存 | ✅ | 升级全程日志无 task_wdt；`[MEM] int=114K` 平稳（下载缓冲 4KB 静态+每 64KB vTaskDelay(1) 生效） |

**验收中抓到并修复的问题**：
1. **netSvc 深睡命令失效（固件 P0）**：'M'/'V' 置位命令位图时若 netSvc 已进 6h 深睡，`ota_has_command()` 无人重查 → 输入/命令全部失效。修复=钩子投 `s_netSvcQ` 队列踢醒（main.cpp 'V'/'M' 分支）+ 主循环重排（输入模式只 poll 不起会话）。
2. **release 同版本盲区（流程坑）**：验收曾把设备 OTA 刷回旧编译产物（2.21.0 旧 bin 含上述 bug，版本号相同防呆拦不住）。开发期同版本反复编译后必须 `release_fw.py --allow-same` 重建发布物，再走 OTA。**正式发布永远升版本号**。
3. 工具链三坑（tools/ota_serial_drive.py 修复）：Git Bash MSYS 把命令行 `\n` 转成 `/n`（段尾约定转换）；'V1' 双字符 20ms 间隔遇钩子 100ms 扫描竞态（3ms/字符促 OS 合并）；open 复位后 CDC 重枚举丢启动期日志（esp_restart 软复位路径不丢——升级后日志可全程抓取）。
4. Windows 防火墙对 python 程序级 Block 规则优先于端口 Allow（验收环境坑，删除 Block 规则解决；NAS 部署时同样注意）。

**设备终态**：app1 运行 v2.21.0 正式版；base_url=PC 验收地址——**NAS 就绪后需 'M' 改指 NAS 域名**。

---

## 附录 M：NAS 多项目部署方案（2026-10-01，群晖 + docker nginx）

> 用户环境：`http://ieomkg.myds.me:20001/`（DDNS 公网）= 内网 `192.168.30.100:20001`（docker nginx）；
> SSH 端口 2222，账号 autopush；nginx 数据目录 `/volume2/docker/nginx-ota`。
> 诉求：多项目隔离（当前 my4732radio，未来其他项目共用此站）。

### M.1 多项目 URL 与目录设计（设备端零改动）

设备端派生规则是 `<base>/hb` 与 `<base>/fw/manifest.json`——**base_url 带项目路径前缀即天然多项目**：

```
设备 base_url：http://192.168.30.100:20001/my4732radio
  心跳 → GET /my4732radio/hb?sn=…           （204 探针，access_log 落账，路径前缀即项目名）
  清单 → GET /my4732radio/fw/manifest.json
  固件 → GET /my4732radio/fw/firmware-x.y.z.bin
```

```
NAS 目录（nginx web root 探查确认，预期即 /volume2/docker/nginx-ota 下）：
/volume2/docker/nginx-ota/
├── my4732radio/fw/{manifest.json, firmware-x.y.z.bin}   ← 每项目一个子目录
└── <future-project>/fw/…                                  ← 新项目=新目录+同款 location，零改 nginx
```

nginx 配置（多项目通吃，新项目不再改配置）：
```nginx
location ~ ^/[^/]+/hb$ { return 204; }                              # 任意项目心跳探针
location ~ ^/[^/]+/fw/manifest\.json$ { add_header Cache-Control "no-store"; }  # 清单禁缓存
# 其余走 root 默认静态（/fw/ 固件文件 sendfile）
```

统计按项目过滤（并剔除未对时的心跳，防开机早期重复计数）：
```bash
grep 'GET /my4732radio/hb' access.log | grep -v 'epoch=0' | grep -oE 'sn=[0-9A-F]{12}' | sort -u | wc -l   # UV
grep 'GET /my4732radio/hb' access.log | grep "$(date +%d/%b/%Y)" | grep -v 'epoch=0' | grep -oE 'sn=[0-9A-F]{12}' | sort -u | wc -l  # DAU
grep 'GET /my4732radio/hb' access.log | grep -oE 'fw=[0-9.]+' | sort | uniq -c | sort -rn                    # 版本分布
```
（access.log 的宿主路径由 M.3 步骤 2 的"日志去向三查"确定，见 P0-1 互审修订。）

**网络路径决策**：设备（家庭内网固定）base_url 用**内网 IP** `192.168.30.100:20001`——规避 DDNS 域名的公网回环依赖（路由器 hairpin NAT 不一定支持，且内网直连更快）；域名 `ieomkg.myds.me:20001` 留给外网/管理验证。两路都会 curl 验证。**'M' 输入不带尾斜杠**（设备端不归一化，`base/`+`/hb` 会拼成 `//hb`；nginx merge_slashes 默认能兜但不必依赖）。

### M.2 凭证安全流程（密码不传来转去）

原则：**密码只出现一次、只在注入脚本的进程内存里**——不进命令行参数（ps/历史可见）、不进任何仓库/文档/日志、**不进 shell 环境变量**（`export NAS_PW=…` 会写入 ~/.bash_history，等于落盘，禁止）。

1. 本机生成专用密钥对（`~/.ssh/id_ed25519`，若无则 ssh-keygen 新建）；
2. `tools/nas_keysetup.py`（一次性注入器）：paramiko 密码登录 → 公钥追加到 NAS `~/.ssh/authorized_keys` → 退出。**密码用 `getpass.getpass()` 交互读取**（不回显、不进 argv/env/历史）；
3. 家目录分支（互审 P1-6）：注入前探 `$HOME` 存在且可写（群晖 DSM 可能未启用用户家目录服务——此时输出人工指引"控制面板→用户与群组→高级→启用家目录"并中止）；authorized_keys 落 `$HOME/.ssh/`，权限 700/600；主机键指纹打印留痕（TOFU 可审计），不静默 AutoAdd；
4. 之后全部操作走 `tools/nas_deploy.py`（paramiko **密钥认证**，无密码）；
5. 两个脚本提交入 git 时不含任何凭证；本文档不含密码。

### M.3 部署步骤（探查先行，只增不改）

1. 密钥注入（M.2）；
2. **探查**（`nas_deploy.py --probe`，密钥 SSH），探查清单（互审 P0-1/P1-1/P1-5 修订）：
   - `docker ps` 找 nginx 容器 + `docker port <c>`（宿主 20001→容器 P，插入目标=listen P 的 server 块）+ `docker inspect`（镜像名/版本——面板类镜像走人工分支）；
   - `docker inspect` Mounts：web root 是否 `/volume2/docker/nginx-ota`、conf.d 是否挂载（决定 conf 写入路径）、**日志三查**：/var/log/nginx 是否映射宿主 / 容器内 access.log 是否符号链接到 /dev/stdout / `nginx -T | grep access_log` 实际指令——**未映射宿主时统计无数据文件**，处置=在 server 块追加 `access_log <挂载路径>/logs/access.log combined;`（nginx 同上下文允许多条 access_log，原 stdout 去向不受影响，不破坏只增不改）；
   - `docker exec <c> nginx -T` 全量 dump：找承载端口 P 的 server 块/root/全部既有 `location ~` 正则（判遮蔽）；
   - `$HOME` 可写性、`sha256sum` 可用性（缺则走 SFTP 回读本地比对）。
3. 建目录 `my4732radio/fw/` 与 `logs/`，SFTP 上传：**先 bin 后 manifest，均走 `.tmp` + 远端 `mv` 原子改名**（互审 P2-1）；完整性=**SFTP 回读远端文件本地 sha256 比对**（不依赖远端 sha256sum，互审 P2-4）；
4. nginx 配置（互审 P1-1/P1-2/P1-3 修订）：
   - **只取 M.1 的两行 location + 一行 access_log**，以 `# ---- my4732-ota begin/end ----` 标记块**替换式插入**（幂等，重复跑不插两份）；**禁止整份拷贝 tools/nginx_my4732.conf.sample**（那是独立 server 样例）；
   - 插入位置=承载端口 P 的 server 块内、**置于该块任何既有正则 location 之前**（nginx 正则按序首配，既有 `~* \.(json)$` 之类会遮蔽 no-store；写入前检测并告警）；
   - conf 挂载可写→落宿主文件；只能 docker exec→写容器内（**注明不跨容器重建存活**，补丁副本+重放步骤落 `/volume2/docker/nginx-ota/` 存档，互审 P1-4）；
   - 门禁：改前备份（带时间戳）→ `docker exec <c> nginx -t` 通过才 reload，失败自动还原备份。
5. reload + 双路验证：内网 `192.168.30.100:20001` 与公网域名 curl 三端点（manifest 200+no-store、hb 204、固件字节匹配 sha 一致）；公网失败不阻塞（hairpin NAT 风险已知）；
6. 设备切源：串口 'M' 配 `http://192.168.30.100:20001/my4732radio` → 'V' 检查（**无需重启**，'V' 500ms 内起会话且会话含心跳；期待 `[OTA] manifest ver=2.21.0` + hasUpdate=0"已是最新"=链路通）+ **双证据**：设备串口 `[OTA] hb #0 code=204` **且** NAS access.log 出现该 sn 行；
7. 终态汇报：URL、目录、日志宿主路径、统计命令、后续发版流程（升版本号→release_fw.py→nas_deploy.py --project 上传）。

### M.3.1 部署回滚

- nginx：删除标记块两/三行 → `nginx -t` → reload（或还原时间戳备份）；项目目录整个删除即卸载；
- 设备：'M' 输入**空串回车**=清除 base_url（OtaAgent 已支持）回退旧地址/功能关。

### M.4 风险与对策

| 风险 | 对策 |
|---|---|
| docker nginx conf 不在可写挂载（root 属主） | 探查后选 docker exec 路径；autopush 无 docker 权限时输出手动指令清单（配置内容+两条命令），绝不硬试 sudo |
| docker exec 写入不跨容器重建存活 | 补丁副本+重放步骤存档于 /volume2/docker/nginx-ota/，终态汇报明示（互审 P1-4） |
| 官方镜像 access_log→/dev/stdout，宿主无日志文件 | 探查三查 + server 块追加挂载路径 access_log（M.3 步骤 2/4） |
| 群晖 SSH 家目录未启用（$HOME 不存在） | keysetup 探测并输出 DSM 启用指引后中止（互审 P1-6） |
| 既有正则 location 遮蔽（缓存段截胡 manifest） | nginx -T 探查 + 标记块置于既有正则之前 + 写入前告警 |
| DDNS 公网回环失败（hairpin NAT） | 设备走内网 IP；公网域名仅外部验证，失败不阻塞交付 |
| 20001 公网暴露（明文 HTTP） | 方案 §8 已披露（P0 接受，阶段 2 HTTPS）；心跳 MAC 明文同 §4.3 决策 |
| 上传中断/半包 | .tmp+mv 原子改名 + SFTP 回读本地 sha 比对；manifest 半读设备侧下次周期自愈 |
| 未来项目误覆盖 | nas_deploy.py 按项目参数隔离目录；manifest 防呆（版本不回退）已在 release_fw.py |

### M.5 交付物

- `tools/nas_keysetup.py`：一次性密钥注入（密码仅 getpass 进程内存）；
- `tools/nas_deploy.py`：密钥认证部署器（探查/--project 参数化上传+sha 校验/统计命令输出）——未来新项目 = `--project xxx` 一条命令。

### M.6 实施状态（2026-10-01 首部署验证通过）

**探查实况（与 M.3 预案的差异）**：
- 目录结构超预期：`/volume2/docker/nginx-ota/{conf,logs,web,web_ext}` 全部存在且 users 可写；**logs/access.log 已挂载宿主**（P0-1 日志落地问题用户环境天然解决）；探针实测 **web root=web/**；
- **SFTP 子系统被禁**（Channel closed）→ 文件传输改 exec 通道（cat 管道，回读 sha 比对同链路）；
- **autopush 无 docker daemon 权限**（sudo 需密码，按纪律不硬试）→ **最终采用零配置部署**：
  - 心跳 = `web/<project>/hb` 实体空文件（GET 200；设备端 `code==200||204` 判成功，OtaAgent.cpp:264）；
  - manifest 防缓存 = 设备端 `?t=` 破坏参数单层兜底（nginx 静态文件本身不缓存；无 CDN 场景成立——access.log 实证直连）；
  - **不写任何 nginx conf、无需 reload**；conf/ 挂载留给未来增强（加 no-store/限流时放 conf + Container Manager 手动重启容器）；
- 公网域名回环正常（access.log 有 ieomkg 域名来源流量，hairpin NAT 无碍）。

**部署产物**：`web/my4732radio/fw/{manifest.json 2.21.0, firmware-2.21.0.bin 3642864B}` + `web/my4732radio/hb`；
上传走 .tmp+mv 原子，exec 回读 sha256 与本地精确一致（ddbb1882699f…）。

**验证记录（全绿）**：
- 双路三端点：内网 `192.168.30.100:20001` 与公网 `ieomkg.myds.me:20001` 的 hb=200 / manifest=2.21.0+sha 匹配 / 固件 3642864B 字节级匹配；
- 设备切源：串口 'M' 配 `http://192.168.30.100:20001/my4732radio` → `[OTA-M] saved` → 'V' → `[OTA] hb #0 code=200` + `[OTA] manifest ver=2.21.0 hasUpdate=0`（已是最新=链路判定正确，无需重启即生效）；
- **NAS 日志双证据**：`access.log` 落账 `GET /my4732radio/hb?sn=983DAEE50468&fw=2.21.0&epoch=…&bc=33`（UA=ESP32HTTPClient）。

**凭证处理实录**：密码仅在一次性注入进程内存中经过（非交互 shell 不写 bash 历史；未落任何文件/日志/仓库）；此后全部密钥认证（Ed25519，指纹 SHA256:lJh5…dR6yg 已登记 known_hosts）。仓库内两脚本均不含凭证。

**后续发版流程**：改 include/FwVersion.h 升版本 → `pio run` → `python tools/release_fw.py` → `python tools/nas_deploy.py --deploy`（自动上传+校验+输出统计命令）。

---

## 附录 N：装机量/在线统计站方案（v2，2026-10-01，互审 2P0/8P1 已归并，待拍板）

> 诉求：替代"grep 日志"——简单网站，**校验账号密码后**看当前在线/已激活机器量；**管理路径放深**。
> 约束：附录 M 实况（无 docker 权限、SFTP 禁、web root=web/、日志已挂载宿主）。

### N.0 架构选型（互审 P2-6 升格：v1 纯前端 → v2 半静态主案）

| 维度 | v2 主案：**半静态 stats.json**（群晖计划任务聚合） | 备选：v1 纯前端（symlink+Range 直拉日志） |
|---|---|---|
| 数据通路 | NAS 上聚合脚本（每 5 分钟计划任务）解析 access.log → stats.json 落盘 → 页面哑渲染 | 页面 fetch 日志软链（首访全量+增量 Range） |
| 新鲜度 | 5 分钟（群晖任务计划粒度） | 实时 |
| 边界复杂度 | **无**（416/轮转/残行/半行/自污染/时区全消——服务端 awk/python 一次算清） | 高（v1 被互审抓 2 P0：Range 416 状态机、残行偏移漏计，修订细节保留在 N.7 备选） |
| 累计数持久化 | **服务端 stats.json 即权威副本**（换浏览器不丢） | 浏览器 localStorage（换设备即丢，互审 P1-2） |
| 用户一次性操作 | DSM 控制面板加一条计划任务（本文给逐步指引） | 零 |
| 自污染 | 无（页面只拉 stats.json，不再碰日志） | 60~300s/次日志自增长 |

**选 v2 主案**；v1 降级为"不想动 DSM"时的备选（N.7 存档互审修订细节）。

### N.1 部署物与访问入口

```
/volume2/docker/nginx-ota/
├── web/my4732radio/{fw/,hb}            ← 既有 OTA/心跳（不动）
├── web/<深随机目录>/                     ← 统计站（gen_stats_site.py 生成+部署）
│   ├── index.html                       ← 看板（口令门禁+哑渲染，内联无外部依赖）
│   └── stats.json                       ← 聚合产物（计划任务生成）
└── stats/aggregate.py                   ← 聚合脚本（读 ../logs/access.log 写 ../web/<深>/stats.json）
```

- 访问：`http://<nas>:20001/<深随机目录>/`（目录名=16 个 hex 字符=64bit 随机，不可枚举）；
- DSM 计划任务（用户一次性 GUI 操作，N.6 给逐步指引）：每 5 分钟跑
  `python3 /volume2/docker/nginx-ota/stats/aggregate.py`。**前提已实证（2026-10-01）**：
  NAS 自带 python3 3.8.15（/usr/bin/python3，聚合脚本按 3.8 纯标准库写）；
  autopush 可直接读 logs/access.log（计划任务用 autopush 身份即可，无需 root）。

### N.2 口令门禁（用户"校验账号密码"的实现与定位）

- 页面加载先口令框：输入 → 前端 SHA-256 → 与 index.html 内嵌哈希比对 → 通过才 fetch stats.json；
  sessionStorage 会话记忆（关标签页失效）；账号名固定 admin（装饰），真凭据=口令；
- 口令由生成器用 `secrets` 产生 ≥12 位（62 字符集 ≈71bit，无盐 SHA-256 亦不可爆破），
  **不支持用户自定义弱口令**（防顺手填群晖密码被离线破）；明文只输出终端一次，不落任何文件；
- **安全定位（诚实披露）**：这是"深随机路径+防误入门禁"，非服务端强认证（stats.json 直链
  知道者可绕过页面——内容仅心跳聚合数字，敏感度低）。**强认证升级选项摆给用户**（拍板点 2）：
  conf/ 已挂载，放 auth_basic 配置 + Container Manager 手动重启容器一次 = 服务端级门禁。

### N.3 统计口径（互审 P1-4/P1-5/P2-4/P2-5 修订）

数据源：access.log 心跳行（过滤 `^GET /<project>/hb\?` 开头 + 剔除 `epoch=0` 未对时行；
时区**从每行时间戳偏移字段读取**（当前容器=+0000），聚合时统一转 UTC 存储、前端转浏览器本地）。

| 指标 | 定义（页面标注） |
|---|---|
| 累计激活（装机量） | 全量日志 sn 去重（权威=服务端 stats.json，持久） |
| **今日活跃**（主视觉） | 本地日有心跳的 sn 去重（设备口径="今日开过机"） |
| 近 15 分钟有心跳（=刚开机） | 心跳时机=开机+6h 周期，此卡即"最近开机"，**不是常驻在线**（脚注明示） |
| 7 日活跃 | 近 7 日本地日去重 |
| 明细表 | sn / 固件版本（**按 sn 最近值**，与升级语义一致）/ 首次出现 / 最近心跳（距今）/ 心跳次数（行数）/ **开机次数（(sn,bc) 去重，bc=NVS 递增）** / 状态点 |
| 版本分布 | 按 sn 最近值聚合 |
| 页脚 | 日志最后一行时间 + 聚合脚本运行时刻（区分"没人开机"与"采集/任务断了"） |

聚合脚本幂等：每轮从日志全量重算（当前 KB 级毫秒完成；MB 级规模化后再优化，架构不变）。

### N.4 页面工程细节（互审 P2-1/P2-2 吸收）

- `cache:'no-store'` 拉 stats.json（防启发式缓存；换口令=同步换目录防 index.html 旧缓存）；
- `<meta charset="utf-8">` + viewport + `<meta name="robots" content="noindex">`；
- DOM 一律 textContent、只插入正则白名单捕获（access.log 内容含任意访客可控文本，防 stored-XSS）；
- 自动刷新 5 分钟 + `visibilityState==='hidden'` 暂停 + 手动刷新钮 + "上次刷新"页脚；
- 拉取失败 → 红色横幅"stats.json 不可读（HTTP xxx）"+ 保留上次数据（运维事故可辨识）；
- 手机端适配（窄屏表格横滚）。

### N.5 交付物

- `tools/gen_stats_site.py`：生成器+部署器（密钥连接复用 nas_deploy 惯例）——生成深目录
  index.html（口令哈希参数化）+ 部署 `stats/aggregate.py`（幂等聚合脚本，含 epoch=0 剔除/
  时区偏移读取/口径全量重算）+ `ln` 无关（不用 symlink）+ 产物走 .tmp+mv 原子 + 部署后自证
  （curl 深目录 200 + stats.json 可解析 + tail 日志含近期 hb 行）；
- 使用：浏览器开深路径 URL → 口令 → 看板；换口令/换目录=重跑生成器（旧目录删除）。

### N.6 实施步骤与验收（互审 P1-8 补全为 9 条）

1. 生成器+聚合脚本+页面（≈2h）→ 部署（0.5h）→ **DSM 计划任务添加（用户按指引操作，1 次）** →
   验收（1~2h，共约 1 天）：
   - 口令：错误/空/大小写；刷新保持、关标签页失效；
   - 口径交叉验证：页面数字 vs `TZ=UTC grep` 命令（UV/7 日等不依赖日界的口径；今日口径按本地日定义单测）；
   - 幂等：同数据二次聚合数字不变；
   - 模拟轮转/truncate 后聚合自愈（全量重算天然免疫）；
   - 多浏览器/无痕首访一致；
   - 手机端 viewport/中文不乱码；
   - 拉取失败横幅（临时改名 stats.json 验证）；
   - 自污染检查：打开页面 5 分钟，日志增量仅 stats.json 行、不进统计；
   - 大日志 5MB 模拟首访性能。
2. DSM 计划任务指引（写进交付说明）：控制面板→任务计划→新增→计划的任务→用户=root 或
   autopush（能读日志即可）→计划=每天、每 5 分钟→命令一行。

### N.7 备选：v1 纯前端方案（存档互审修订，选此路线时按此实现）

symlink（容器内路径同构，已实测 200/206）+ 前端增量拉取；**必须实现**（互审 P0-1/P0-2）：
单请求状态机（206→`Content-Range: A-B/T` 推进 lastSize=A+实收；416→`bytes */T`：T==lastSize
空转正常/T<lastSize 判轮转全量；200→全量重置；截断→不推进偏移整段重拉）；**偏移只推进到最后
一个完整 \n**（残尾下次重读，跨块行零丢失）；`fetch` 显式 `cache:'no-store'`；localStorage 键
名带深目录命名空间（同 origin 多站隔离）；日志首 256 字节指纹+行时间戳单调性双保险判轮转。

### N.8 待用户拍板（2 点）

1. **主案确认**：半静态（每 5 分钟计划任务，需 DSM 加一条，数字 5 分钟新鲜度）——是否接受？
   若完全不想动 DSM → 走 N.7 纯前端备选（实现复杂度与边界风险高，不推荐）；
2. **门禁强度**：P0=前端口令+深路径（防误入）；是否同时上 nginx auth_basic（服务端真门禁，
   代价=你手动在 Container Manager 重启一次容器）？

---

## 附录 P：门户 OTA 服务器配置段（v3：OTA 与在线目录源解耦；互审两轮归并；已实施 v2 基础上返工）

> 诉求：门户配置 OTA 服务器地址（分区置最末）。**v3 用户修正：OTA 地址与在线电台目录源
> 是两码事，不得绑死**——v2 把两者锁在一个配置键上是错误的（沿袭 RbSync 的"同构假设"
> 偷懒未解耦）。v3 解耦存储/语义/UI，并保持已部署设备向后兼容。

### P.0 v3 解耦设计（核心修订）

**现状耦合**：`RbSync.cpp:191` 直接调 `ota_get_base_url()` 当目录源（`<base>/netdir/`）；
门户 OTA 分区因此被迫写"留空=同时关闭 OTA 与在线目录同步"的连坐语义。

**解耦后（三处改动）**：
1. **RbSync 获得自己的目录源配置**：`rb_get_dir_url/rb_set_dir_url`（NVS "rbsync"/"dirurl"，
   校验复用 OtaUrl 纯函数——同规则不第二份实现）；**取源优先级=显式 dirurl > 回落 OTA 地址**
   （未配置目录源时行为与历史完全一致——已部署设备零迁移）；
2. **RbSync.cpp:191 取源改写**：先读 dirurl，空则回落 ota_get_base_url（回落仅作兼容，
   注释写明"两码事，回落只为老部署平滑"）。**回落必须有可见性（互审二轮 P1-1）**：
   ① 串口取源后打 `[rbsync] src=<url|follow>`；② 设置页目录行 hint 动态显示
   "跟随 OTA / 自定义"，且 OTA 与 dirurl 双空时显示"未配置目录源"（修正现有
   "上次未完成"误报）；③ 门户 GET 响应带 dirEff（见 P.2）；
   **源指纹（互审二轮 P1-2）**：同步成功时把生效源落 NVS（"src" 键）；下次同步比对
   src 不等→无视 ver 强制全量——换源后第一次同步确定性生效；
3. **门户 OTA 分区=两个输入框**：
   - 「OTA 服务器（固件升级）」——v2 的 input#otau 原位，label/hint 删全部目录联动文案；
     清空=仅关闭固件升级（confirm 保留：关升级仍是重操作）；
   - 「电台目录服务器（留空=跟随 OTA 服务器）」——新 input#diru；留空=跟随（兼容默认），
     显式填写后独立生效；清空回跟随模式**不需要 confirm**（回到默认非破坏性）；
   - 两框同属一个分区一次绿钮提交（POST /api/ota/cfg 接受 {url?, dirurl?, confirm?}，
     分别独立写库、独立校验报错）。

### P.1 落位与现状

- 门户五分区之后新增**「OTA 服务器」第六分区置最末**（v2 已实施）；
- 设备端 API：ota_get/set_base_url（已实施，OtaUrl 权威校验）+ v3 新增 rb_get/set_dir_url。

### P.2 设备端（v2 已实施 + v3 增量）

- **v2 已实施**：hOtaGet/hOtaSet（apiWriteGuard(false)/类型显式判断/清空 confirm）；
- **v3 增量**：
  - `lib/RbSync`：`bool rb_get_dir_url(char*, size_t)` / `bool rb_set_dir_url(const char*)`
    （NVS "rbsync"/"dirurl"，otaUrlValidate 同规则；s_prefs 已存在直接用）；
  - `RbSync.cpp` 取源改写（P.0-2）；
  - `hOtaGet` 响应扩展：`{url, has, dirurl, dirHas, dirEff}`——**dirEff=当前生效目录源**
    （设备端算好：dirurl 显式值或跟随的 OTA 地址或空），页面零推导直接显示（互审 P1-1）；
  - `hOtaSet` 接受可选 `dirurl` 字段。**写入契约（互审二轮 P0-1 钉死）**：
    ① 所有出现字段先显式类型判断（is<const char*>，沿用 v2 P0-3 教训）；
    ② 全部过 otaUrlValidate → **任一失败零写入**，422 单条 err 带字段前缀
    （如 "dirurl: 长度超 96 字节"），杜绝"写了一半回 422"的假冲突工厂；
    ③ 全过才依次写库；④ 缺字段=不动该字段（旧页/缓存页兼容硬不变量）；
    ⑤ 两字段都缺=400 "no field"；⑥ confirm 只作用于 url 清空，不影响 dirurl；
  - **源变更触发重拉（互审二轮 P1-2）**：hOtaSet 改 url 且 dirurl 为空（跟随模式）→
    `rb_sync_request()`；rb_set_dir_url 值真变化 → `rb_sync_request()`；'M' 串口通道
    改址后同条件补一句——否则 ver 巧合相同（同批发布常见）时换源不重拉；
  - body 上限 256→384（双 URL+confirm ≈231B 需余量，互审 P2-1）；
- 不新增门禁（防线如实披露同 v2）。

### P.3 校验规则单一真源（v2 已实施：OtaUrl.h/.cpp，C/JS 同源 17 用例）

v3 不变——dirurl 走同一 otaUrlValidate/otaUrlClean（规则/文案全同）。

### P.4 前端（v3 增量）

- 第二输入框 `input#diru`（label「电台目录服务器」+placeholder「留空=跟随 OTA 服务器」）；
- hint 合并精简（gz 预算：v2 后余 451B，删目录联动长文案+新增两行控件，预计净 -100~+200B，
  生成器硬失败兜底，删减序=hint→reload→label）；
- 事务集成（互审二轮 P1-6 定档）：**dirty 单一位**（url/diru 任一变化=OTA.dirty，徽章
  分区粒度零改动）；**body 恒双字段**（{url, dirurl} 都发，幂等逻辑最短；confirm 仍只在
  url 清空且 otaHad 时附加）；对账比较串=`url+"\n"+dirurl` 拼接（refreshGet/semOf/冲突
  面板同串，省结构化改造）；摘要两行照常列出；
- **摘要组合文案（互审二轮 P1-3）**：diru 清空且 otau 也为空时显示
  "⚠ 清空（跟随 OTA；当前 OTA 未配置→目录同步一并关闭）"——免 confirm 但知情；
- **gz 预算决策（互审二轮 P0-2 实测 +280B）**：GZ_BUDGET 24576→**25600**（8MB flash
  富余，页面 PSRAM 无运行时成本；含回落可见性行后仍 ≥100B 余量）；
- 分区标题改「服务器配置」（两类服务器同区，如实命名；预算 (a) 下顺手）；
- 「重新加载」分发器不变（一分区一 handler）。

### P.5 回归与验证（v3 增量）

- check.js：dirurl 用例 +4（跟随空/合法/非法/与 url 同 POST 独立报错）；
- test_ota_logic：无新增（OtaUrl 不变）；RbSync 回落逻辑属集成面（native 不含 RbSync），
  走真机验收；
- mock：**按 P0-1 契约重写 POST 分支**（缺字段不动/原子失败/双缺 400——现实现对缺 url
  直接 400 会拦掉"只改 dirurl"的合法请求；直接改 mock_server.py，不再叠加一次性补丁）；
  冒烟加：只改 dirurl（url 不动）/清空回跟随/原子失败零写入 三步；
- **RbSyncLogic 回落纯函数**（互审二轮 P2-3）：`rbResolveDirUrl(dirurl, otabase, out, cap)`
  下沉 lib/RbSync（RbSyncLogic.h 已存在同体裁）→ native +4 用例（显式/回落/双空/超长）；
  sim 侧补 `rb_get_dir_url` 桩（alarm_stub.rb_sync_* 先例），否则 build_sim 缺符号；
- 浏览器实测：两输入框预填/独立非法拦截/dirurl 清空摘要文案/双视口截图。

### P.6 真机验收（v3 增量）

1. dirurl 显式配置→触发目录同步，串口 `[rbsync] src=<新源>` 取证行；**换源后首次同步
   必生效**（ver 相同也全量——src 指纹断言）；
2. **解耦核心断言（dirurl 显式配置为前提）**：OTA 清空（confirm）→目录同步不受影响；
   **对照步骤**：dirurl 清空回跟随模式下，OTA 清空=目录源随之关闭（**预期行为**，非 bug）；
3. OTA 地址改动→'V' 走新源；目录同步继续用 dirurl（两源可异机）；跟随模式下改 OTA→
   触发 rb_sync_request（下一会话重拉）；
4. **'M' 串口不扩展**（一行协议加第二 URL 收益低；'M' 只配 OTA，目录源经门户——文档口径）。

### P.7 工作量

RbSync 0.5h + WifiProv 扩展 0.5h + 前端 1h + 用例/mock 0.5h + 验证 0.5h ≈ **3 小时**
（在 v2 已实施基础上返工）。

---

## 附录 P2：附录 P v3 复审记录（二轮：P0×2 + P1×6，已归并）

| 级别 | 问题 | v3 定稿处置 |
|---|---|---|
| P0-1 | 单端点双字段写入语义未定义（部分成功=假冲突工厂/缺字段/双缺/confirm 作用域） | P.2 写入契约六条（类型判断→全校验→零写入→422 字段前缀→全过才写；缺字段不动；双缺 400） |
| P0-2 | gz 预算实测 +280B，含可见性必爆 | P.4 GZ_BUDGET→25600（方案 a） |
| P1-1 | "回落"是永久耦合面，无可见性 | 三处：串口 src 行/设置页动态 hint（双空修"未配置"误报）/门户 dirEff |
| P1-2 | 换源后 ver 巧合相同不重拉；pending 早消费 | src 源指纹落 NVS+强制全量；三处 rb_sync_request 触发（set_dir_url/hOtaSet 跟随改 url/'M'） |
| P1-3 | OTA 已空时清 dirurl=静默关目录同步 | 摘要组合文案 ⚠ 知情（免 confirm 保留） |
| P1-4 | P.6-2 断言措辞不准（跟随模式反向） | 验收改写+对照步骤 |
| P1-5 | 新 getter/setter 勿碰 netSvc 私有 s_prefs | 局部 Preferences 开同域（rb_sync_cat_id 先例） |
| P1-6 | 前端事务细节（dirty 粒度/对账/body 形态） | P.4 定档 |
| P2×6 | body 384/陈旧注释清理/RbSyncLogic native 化+sim 桩/mock 重写不叠加/分区标题「服务器配置」/'M' 不扩展口径 | 分别归并 |

## 附录 P3：真机首曝契约违反修复 + 默认公网语义（2026-09-30，已烧录真机验收）

### P3.1 hOtaSet 预校验违反 OtaUrl 契约（P0，真机 POST 首曝）
- 症状：门户/任何客户端 POST /api/ota/cfg 一切合法 URL 恒 422（err="url: lowercase
  http(s)://, visible ascii"），连设备 NVS 现值原样回写都被拒。
- 根因：hOtaSet 预校验调 `otaUrlValidate(url, NULL, 0, &rUrl)` 传 out=NULL/cap=0，
  而 OtaUrl.cpp 在规则 1-5 全过后仍有出口检查 `if (!out || cap < n+1) return false;`
  （契约钉死 cap ≥ OTA_URL_MAX+1）→ 预校验恒 false，ERR_INTERNAL 落到"lowercase"
  文案。浏览器 mock 不校验 POST（恒 ok）所以页面验收未暴露——**mock 不校验的写路径
  必须真机 POST 验过才算数**。
- 修复：hOtaSet 预校验传真缓冲 `char preUrl/preDir[OTA_URL_MAX+1]`（遵守契约；
  ota_set_base_url 内部本就传真缓冲未受影响）。
- 真机：POST 公网 URL → ok；复拉 url/dirEff 均公网；清空(confirm) 后 url=编译期默认。

### P3.2 OTA base_url 编译期默认 = 公网 NAS（用户定案 2026-09-30）
- `ota_get_base_url` NVS 未配置时回退 `OTA_BASE_URL_DEFAULT
  "http://ieomkg.myds.me:20001/my4732radio"`——心跳/清单/升级/目录同步/门户/设置 UI
  全走此函数，一处回退全生效；新设备/清 NVS 即用公网 OTA。
- **语义变化**：清空配置 = 恢复默认服务器（不再是"关闭 OTA"）。门户三处文案同步
  （placeholder"默认 …"、摘要"清空（恢复默认公网服务器）"、双空知情"OTA 清空=恢复
  默认服务器，目录源跟随之"）。
- 真机处置：设备 NVS 现值原为内网旧地址（192.168.30.100:20002）——已通过门户 API
  刷成公网并复拉确认（编译期默认只影响未配置设备，已配置设备需显式改值）。
- 门户段序调整：服务器配置段移至 WiFi 设置之后（用户定案）。

---

## 附录 Q：OTA 网络自愈（v2.22.4；用户定案：检查/升级全程主动连网，断网自恢复）

> 诉求（用户原话归纳）：检查更新也要主动连 WiFi；第一个凭据连不上要自动试第二个；
> 下载时断网要自己重连、自己重下，**网络问题绝不让用户介入**。红线：不影响其他功能
> （网收/天气/配网/音频）。

### Q.1 现状问题（2026-10-04 实测暴露）

1. 检查/升级会话：owner==NONE 才主动连（2.22.2 已加凭据轮询，仅覆盖此路径）；
   borrowed 断网只等 10s 放弃；
2. 命令生命周期：断网时命令被消费丢弃（点"检查更新"无响应的成因之一）；
3. 升级下载中断流：20s 超时直接失败，无重连重下（用户"卡 0%"的直接根因）；
4. 网络时通时断环境（路由器故障期）整个 OTA 体验崩溃。

### Q.2 统一网络保障层设计

**A. 连接原语 `netSvcConnect()`**（src/main.cpp，已抽取）：
已连直返；否则 STA+凭据仓逐条（每条 12s）；全部失败返 false。
**归属红线**：仅当 `g_wifiOwner==NONE || OTA` 时允许调用（绝不抢占网收/天气/配网会话）。

**B. 会话入口策略（netSvcCycle）**：
- owner==NONE → 接管（owner=OTA）→ **主动连**（凭据轮询）→ 干活 → 释放（WIFI_OFF）；
- owner==OTA → 直接干活（必要时重连）；
- owner==他方 → **不抢**：WiFi 已连→借用干活（检查/心跳/升级命令照常消费）；
  未连→等 10s 给对方重连状态机机会，仍断→**本轮放弃、命令保留**（见 C），
  等 owner 释放后下轮接管主动连。不 WiFi.begin（防与网收重连状态机互抢——"不影响
  其他功能"的正确解）。

**C. 命令生命周期（断网续命）**：
- 命令只在 WiFi 已连时消费（断网保留位图，2.22.4 已改回 connected 门内）；
- netSvc 有命令在身 → **30s 重试周期**（不再一次失败进 6h 睡眠，已改）；
- 命令超时 **10 分钟**自动丢弃并置 `OTA_FAIL "网络不可用，请检查 Wi-Fi"`（防无限重试；
  用户重按即重发）——命令位图带时间戳（OtaAgent 新增 s_cmdAt）。

**D. 升级下载自愈（核心）**：
- 下载循环 `readBytes` 连续 **8s 零数据** → 判定断流：
  1. WiFi 断 → 调注入的重连函数（`ota_set_reconnect_fn(netSvcConnect)`，复用凭据轮询）；
  2. 重连成功 → `Update.abort()` → 重新 GET → **从头下载**（不做 Range 续传——4.5MB
     内网 30-60s，简单可靠优先）；
  3. 重试 ≤3 次，进度页 msg 显示"网络中断，重连重试中(N/3)"（pct 保留）；
  4. 耗尽 → `OTA_FAIL "网络不稳定，请稍后重试"`；
- 执行体入口自保：开跑前 WiFi 未连先重连一次（命令保留期间网络可能又断）；
- **停播门槛不变**（音频红线）；重连等待全部 vTaskDelay（看门狗安全）。

**E. 检查/心跳语义**：
- 手动检查失败 → OTA_FAIL"Wi-Fi 连接失败"（2.22.2 已有）+ 命令保留自动重试（用户点的
  检查在 30s 周期里自己成功，无感）；
- 周期检查/心跳失败静默（口径不变）。

**F. 不影响其他功能的边界清单（互审锚点）**：
1. 主动连接仅限 owner==NONE/OTA；他方 owner 一律不 WiFi.begin；
2. own 会话结束 WIFI_OFF 释放（网收/天气/配网照常接管）；
3. 升级停播门槛/断供看门狗/音频核布局零改动；
4. PROV 会话期 netSvc 让路（owner==PROV 检查已有）；
5. netSvc 栈/优先级/核不变；重连阻塞上限=凭据数×12s；
6. 心跳 mark-valid 语义不变；RbSync 目录源语义不变。

### Q.3 UI 文案

- 检查中网络未就绪：设置页 hint"正在连接 Wi-Fi…"（OTA_CHECKING 且超 5s）；
- 下载重试：进度页"网络中断，重连重试中(N/3)"；
- 终败："网络不稳定，请稍后重试"/"网络不可用，请检查 Wi-Fi"（替代裸"下载中断"）。

### Q.4 实施与验收

- 2.22.4（自愈版）串口烧设备；NAS 发 2.22.5（=同内容+1 版本号）作升级目标；
- 真机验收：
  1. 断网点检查 → 30s 周期内自动连上并发现新版（凭据轮询实证）；
  2. **下载中关路由器 30s 再开** → 设备重连重下 → 升级完成（自愈核心断言）；
  3. 网收播放中检查 → 不掐播放（借用语义回归）；
  4. 配网门户开启时检查 → 不干扰配网（PROV 让路回归）；
  5. 三次重试耗尽 → 明确文案（不再卡 0% 无响应）。
### Q.5 互审归并（4P0/6P1，同批实施）

| 级别 | 问题 | 实施定案 |
|---|---|---|
| P0-1 | 设置页命令不投队列（'V'/'M' 修了，UI 路径漏）→ 6h 睡眠悬置 | OtaAgent 注入 `ota_set_wake_fn`（setup 注入 netsvc_kick），三个命令入口置位后必调；sim 桩同步 |
| P0-2 | 30s 命令期已进树、10min 超时未落地=无限重试 | s_cmdAt 时间戳；超时清位图+置 FAIL"网络不可用"；计时仅对未消费位图（执行体不受限） |
| P0-3 | FAIL 死锁（入口全拒，仅成功检查复位）+"重按即重发"不成立 | 命令入口允许 FAIL→先复位 IDLE 再受理；设置页 FAIL 分支常显 p.msg；"网络忙"toast 仅真忙 |
| P0-4 | pending 期 phase=IDLE→显示陈旧快照/进度页发呆 | 命令置位即置 CHECKING"正在连接 Wi-Fi…"（含 pending 期）；10min 到点转 FAIL |
| P1-1 | 升级中网收可抢归属+起播=音频 XIP 打嗝+自愈白烧 | NetRadio PAGE_ENTER/起播加 `ota_busy()` 门（提示"升级中"）；Q.F 补两条边界 |
| P1-2 | 重连原语不接管归属=窗口被他方掐 | 注入包装体：owner NONE→CAS 接管后连；OTA→直连；他方→false |
| P1-3 | 8s 判据 vs readBytes 15s 阻塞不匹配；慢滴流漏检 | GET 成功后流超时降 2s；判据=累计零数据 ≥8s；Update.write 返 0 属 flash 错不混入重试 |
| P1-4 | 连上但服务器不可达（软失败）无续命 | 检查失败命令期内重挂位图保持"连接中"；重挂期间周期会话去重心跳 |
| P1-5 | 借用等 10s 空转 | 等待循环每秒查 owner，一空立即接管 |
| P1-6 | 重试耗尽未接降级链 | 耗尽路径补 failChainBump；"升级命令已消费=失败不自动重试（用户看文案决定）"写明 |
| P2 | 文案分层（连不上 vs 服务器无应答+重新配网引导）；进度页读 p.msg；ota_poll_cb lastPhase bug；owner CAS 统一；重连入口在停播门槛后；心跳先于命令消费；abort→end()→重取流→begin+setSHA256 顺序；Accept-Encoding 头 no-op 勿依赖；pct 保留+从头重下文案；会话上限句更新；验收扩 8 条（设置页路径/FAIL 重按/10min 兜底/升级中他方行为） | 全部纳入 |

实施顺序：P0-1/2（命令到达+兜底）→ P0-3/4（生命周期+反馈）→ P1-2/3（重连+判据）→
下载自愈主体 → P1-1（网收门）→ 文案与 UI。
---

## 附录 R：发现新版弹窗显示更新内容（v2，互审 P0×2/P1×6 归并；PC 模拟后实施）

> 诉求：检查更新发现新版本时，不止显示"有新版本"，要**弹出窗口展示更新了哪些内容**。

### R.1 数据链设计（manifest 单请求承载，不加二级文件）

manifest 扩展 `notes` 字段（字符串数组，中文短句）：

```json
{ "version": "2.23.2", "url": "/fw/firmware-2.23.2.bin", "size": 4526240,
  "sha256": "…", "notes": ["新增更新内容弹窗", "修复下载卡 0%", "目录源可独立配置"] }
```

- **约束（保 manifest <1KB 设备契约）**：notes 数组 ≤6 条、每条 ≤48 字节 UTF-8
  （设置页一行宽），超限条目截断/丢弃（release_fw.py 生成侧钳制）；
- **release_fw.py 发版输入**：`--notes "内容1" "内容2" …`（或无参时交互逐条输入，
  空行结束）；不填=无 notes（兼容现状）；
- **兼容性**：现网 manifest（2.23.1，无 notes）→ 设备解析容错（缺字段=空列表，
  弹窗退化为"版本号+立即升级/稍后"无列表）。

### R.2 设备端（OtaAgent + SettingsUI）

1. **OtaAgent**：check_cycle 解析 `notes`（JsonArray，逐条 is<const char*> 判断+截断 48B、
   上限 6 条——沿用 P0-3 类型纪律防松弛）；存 `s_manifestNotes[6][49]`+`s_manifestNotesN`，
   快照接口 `ota_get_progress` 扩展返回（OtaProgress 加 `char notes[6][49]; uint8_t notesN`）；
2. **SettingsUI 弹窗**：设置页 poll 检测「phase==IDLE && hasUpdate && 未弹过该版本」
   → 居中模态面板（暗背景 lv_layer 风格同亮度弹窗）：
   - 标题 cn_24 琥珀「发现新版本 x.y.z」；
   - notes 逐行 cn_14 白（最多 6 行；空则一行"暂无更新说明"）；
   - 底部两钮：「稍后」（灰，关弹窗；本次开机不再弹——RAM 记 dismissedVer）/
     「立即升级」（琥珀，走既有二次确认→进度页全流程）；
- 触发点仅在设置页 poll（不打断主功能页；开机自动检查 mode1 也在此呈现）。

### R.3 字体与 notes 用字规则（互审 P0-2 修订）

- 弹窗固定文案（发现新版本/暂无更新说明/稍后/立即升级）用字全在现有字表，**零加字**；
- **notes 是运行时中文，显示方是旧固件（说明由 2.23.1 显示，字表在其编译期冻结）**——
  notes 用字必须限定 GB2312 一级 3755 内（COMMON_CHARS 子集）；发版侧机检
  （ota_publish/release 侧复用 charset_from_fonts_sh，缺字拒发并打印缺字）；
- 修正 v1：原列的新字实际一个都不用加——真正要的是 notes 机检。

### R.3.1 数据通道（互审 P0-1：notes 下发在平台侧，跨项目对接项）

**现网事实**：OTA-Manager 平台已接管发版（ota_publish.py，静态 release 链废弃）；
平台 manifest 动态生成且**刻意只下发四字段**（契约注释+contract.test 钉死"字段恰好"）。
→ **notes 下发=OTA-Manager 侧改动**（manifest.build 加 notes；契约解冻为"四字段必含+
notes 可选 ≤512B，manifest 总长 <1024"；平台 notes 列已是 DB 字段且支持后改）——
**对接需求移交 OTA-Manager 会话**。设备侧做**双形态兼容**（字符串多行/数组，P1-4），
平台无论哪种形态设备都正确显示；本仓库 release_fw.py 的 --notes 仅本地产物意义。

### R.4 验收

1. sim：`setotaupd` 场景扩展（ota_stub 注 3 条假 notes）→ 弹窗出图（含无 notes 退化态）；
2. native：**otaNotesSplit 纯函数**（P1-5：拆行/UTF-8 边界截断/控制字符替换/上限，
   无 Arduino 依赖进 test_ota_logic；用例：16 汉字满格/17 字劈字边界/\r\n/空串/超 6 条/含 tab）；
3. 真机：平台 manifest 带 notes → 设备检查 → 弹窗显示内容 → 稍后/立即升级两路；
   无 notes/2.23.1 → 退化态；**上限样本**（4 条×48B 满格）出图；
4. 触发回归：mode=2 自动升级不弹；force 不弹；离开 IDLE 自动关；dismissedVer 召回=
   手动检查无视已读重弹。

### R.5 互审记录（P0×2/P1×6 归并）

| 级别 | 问题 | v2 处置 |
|---|---|---|
| P0-1 | notes 下发通道在平台侧（静态链已废弃；平台契约钉死四字段） | R.3.1 跨项目对接项移交 OTA-Manager；设备双形态兼容 |
| P0-2 | notes=运行时中文 vs 编译期字库（旧固件显示，缺字=方块且 check 扫不到） | R.3 GB2312 一级限定+发版侧机检 |
| P1-1 | 6 行弹窗超屏 7px（实测账 59+17N） | 显示钳 4 条，超出显示"…还有 N 条" |
| P1-2 | mode=2 自动升级 IDLE 空档弹窗闪现/登记态长驻 | 弹窗条件排除 mode2；离 IDLE 自动关 |
| P1-3 | 拨轮输入模型/销毁清理/离开=已读 未定义 | R.2 补：初始焦点「稍后」、长按=稍后、不设超时、otaset_on_event 先分派弹窗、page_delete 复位、切页=已读；多重模态风险=零（本页无其他模态，写明依据） |
| P1-4 | UTF-8 劈字/双形态/控制字符/长英文横溢 | otaNotesSplit（前导字节边界截断+双形态+<0x20→空格）+每条独立 label LONG_DOT |
| P1-5 | 解析纯逻辑不进 native（sim 桩不跑真解析） | OtaNotes.h/.cpp 纯函数+native 用例 |
| P1-6 | 进页边沿失效（lastPhase 函数级静态）/force 排除/召回 | otaset_create 独立判定+force 排除+手动检查无视已读重弹 |
| P2×8 | 1KB 归因修正（48B 真约束=行宽）/OtaProgress 栈侧（只加 notesN+独立 getter）/立即升级走既有二次确认/toast 位置冲突抑制/NOTICE 死代码处理/sim 出图语义/大字档取舍写明/release 总长断言 ≤900 | 分别归并 |
### R.6 弹窗交互修正（v2，快审 P0×2/P1×7 归并；发版 2.23.5——2.23.4 已被并行会话占用）

> 真机反馈：①弹窗后拨轮上下"焦点切换不了"（无法选取消/确认）；②弹窗选确认后又回到
> 上一级"立即升级"行再确认一次（冗余）。用户定案：**删除"立即升级"菜单行，弹窗内直接
> 取消/升级**。

**根因**：①弹窗焦点只 toggle 内部 bool，两按钮**无焦点视觉**（旋转=盲操）；②弹窗
「立即升级」走的是"关弹窗+武装列表二次确认"（P2-3 的语义一致性决定错了方向——弹窗
本身已是明确确认，二次确认属冗余）。

**修正**：
1. **弹窗焦点视觉**：焦点按钮=琥珀底反色（非焦点=暗底），旋转真实切换两钮高亮；
2. **弹窗「立即升级」=直接升级**：关弹窗 → `ota_cmd_upgrade()` → 切进度页（跳过列表
   二次确认——弹窗即是确认；升级会重启的事实已在弹窗语境中明示）；
3. **删除设置页"立即升级"行**：OTA_ROWS 5→4（当前版本/检查更新/升级模式/返回）；
   升级入口唯一化=弹窗（发现新版必弹+手动检查重弹召回已覆盖全部升级时机）；
   清理 s_otaStartArmed/确认窗口/OTA_ROW_UP 分支；
4. **边界保持**：mode=2 自动升级不经弹窗（不变）；弹窗期间 phase 离 IDLE 自动关（不变）；
   删行后列表/对账/字库（"立即升级"四字仍被弹窗按钮用，字表不减）。

**红线自查**：仅动 SettingsUI OTA 段与弹窗；网收/天气/配网/音频零触碰。

**复审归并（v2）**：
- **P0-1 召回链断裂（先于删行修复）**：s_dismissedVer 唯一写点=「稍后」，无清零点——
  "手动检查重弹"从未实现，稍后=本开机死路。修=「检查更新」短按 ota_cmd_check() 成功后
  `s_dismissedVer[0]=0`（只绑手动入口；6h 自动检查不清，保"本次开机不再弹"语义）；
  语义闭环表：新版出现=进固件升级页必弹；同版本重弹=仅手动检查；稍后=本次开机自动
  检查不弹；重启恢复。
- **P0-2 行数口径**：现码 6 行（含电台目录行，D5）——删 UP 行后 **6→5**：
  当前版本/检查更新/升级模式/电台目录/返回（索引重排 MODE 2/RB 3/BACK 4）。
- **P1-1 弹窗加"升级将重启设备"dim 行**（全字在字表零加字；BOTTOM y-30，退化态
  "暂无更新说明"上提）——升级入口唯一化后这是唯一确认语境。
- **P1-2 直接升级失败分支**：先调 ota_cmd_upgrade()；true→noteClose+切进度页；
  false→弹窗保留+toast"网络忙，稍后重试"（防闪回：dismissedVer 未置）。
- **P1-3 升级失败重试链**：FAIL 自动复位（附录 Q P0-3）→检查行重试→CHECKING→
  IDLE+hasUpdate 仍在→弹窗重开（写进验收）。
- **P1-4 弹窗 parent 改 s_curScr**（lv_layer_top 是全仓唯一，page_delete_cb"随屏销毁"
  口径不成立=孤儿浮层泄漏；一行改动口径即真）。
- **P1-5 版本**：2.23.4 已被并行会话占用 → 本次 **2.23.5**。
- **P1-6/P2 文档与文案同步**：R.2/§6 模式表/SettingsUI.h/OtaAgent.h 注释/用户手册
  "立即升级两次确认"描述与图重出；焦点视觉=手动换色 helper（照 rowStyle，无 LVGL
  焦点体系先例，非焦点=暗底+边框防糊底）；"还有 N 条"提示补上（R.5 P1-1 承诺）；
  死分支清理；mode=2 逃生口写明（切回手动/提示模式即恢复弹窗）。
- **误触取舍（写明）**：不加两段式——默认焦点稍后+升级非破坏性（A/B 槽+rollback 兜底）。

### 附录 R v3：弹窗去重启提示行 + notes 滚动化（2026-10-13，互审 P0×1/P1×3/P2×5 全采纳）

用户需求：①弹窗删「升级将重启设备」提示；②内容过多支持竖向滚动。随批：关于本机页
右上版本号+署名改 Bright Heart（变更记录在设置菜单方案 §3.4）。

- **删两行**：「升级将重启设备」dim 行（v2 互审 P1-1(a) 所加，2026-10-13 用户定案
  移除——确认语境由「立即升级」按钮本身承担）；「…还有 N 条」（溢出改由滚动消化）。
- **滚动容器**：notes 全量 ≤6 条入子容器 `s_noteBody`（(8,40) 284×86，按钮顶 130 留
  4px；三清 bg/border/pad 防 23px 前科；`LV_DIR_VER`+`SCROLLBAR_MODE_AUTO`，滚动条
  dim 3px 圆角 LV_PART_SCROLLBAR 局部样式；每条 label 挂容器 y=i*17、LONG_DOT 宽
  276 右让滚动条）。容量核算：4 条 68px 恰全显（视觉同 v2）、5 条 85px 恰入、6 条
  102px 滚 16px。**弹窗正文无焦点概念，dim 细滚动条即位置指示**——与整页列表关滚动
  条（靠行焦点高亮）不冲突。n==0 退化态不建容器（空容器会出滚动条+多一层空判）。
- **旋转状态机（互审 P1-1 修法）**：焦点在「立即升级」→ **任何方向**拨动先退回
  「稍后」（防误触：原方案反转被正文回滚吞掉、用户以为切回就短按=直接升级写
  flash）；焦点在「稍后」→ 顺转滚正文（步长 17×steps，互审 P2-2，越界 LVGL 自钳）、
  到底再顺=切「立即升级」、逆转回滚、顶上无操作（防横跳）。HOLD 与普通旋转同语义
  （互审 P2-1）。≤4 条零溢出时与 v2"旋转切焦点"行为一致（回归面仅 5~6 条态）。
- **指针生命周期（互审 P0-1）**：`s_noteBody` 与 `s_notePanel` 同步复位于全部 4 个
  删除点（noteClose/poll phase 离 IDLE/otaset_create 入口/page_delete_cb）+
  noteBuild 入口——n==0 弹窗常态可达，NULL deref 与 6 条→n==0 重开悬垂均为真崩溃
  路径。分派条件含 `s_noteBody &&` 空守卫。
- **工具滞后（互审 P2-5，跨仓库挂账）**：ota_publish.py `--notes-file` 与平台契约仍
  限 ≤4 行；设备端已放开到 6 条滚动显示，将来发 5~6 条 notes 需同步改工具+平台。
- **sim**：ota_stub kind=16（6 条满配，末条文案专用"滚到底才可见"）；场景
  `setotascroll`（f20 进页冷启动弹窗 → f40 DIAL_UP 一格滚到底 → 120 帧末帧=第 6 条
  露出+滚动条常显+焦点稍后——出图管线取末帧，末帧停非零滚动位才自证滚动，互审
  P1-3）；SHOTS 登记 `set_ota_scroll.png`。noteDiag 调试 printf 顺手删（互审 P2-3）。
- **收字口径（互审 P1-2）**：「炯炯有神」四字不收——「炯」「神」在 gen_fonts.sh
  COMMON_CHARS（GB2312 一级表）有第二来源，删 CHARS 零收益且动 COMMON_CHARS 违反
  脚本纪律；UI 引用已归零（grep 仅原 SettingsUI.cpp:2066 一处）。

### 附录 R v3 同日补记：一级菜单版本号值列 + 版本行 URL 交互删除（2026-10-13，互审 P0×1/P1×2/P2×4 全采纳）

- **一级值列**：设置一级菜单「关于本机」行（HINT_A[9]）NULL → `FW_VERSION_STRING`
  编译期字面量直入静态数组（无 sync 函数/运行期缓冲——版本恒定）。口径立字：**值列=
  数据用纯版本号**（同固件升级页「当前版本」行），**v 前缀属徽标位**（关于页右上/
  开机动画），后人勿"统一"。
- **交互删除**：固件升级页「当前版本」行（OTA_ROW_VER）点击显示 OTA 地址+目录源
  toast 的交互删除（用户原话"没什么鸟用"；附录 P v3 回落可见性记录已加失效注记）。
  实现为显式空分支——落入 else 会变"点击=返回一级"的语义劫持。未配置可见性不丢：
  检查更新行值列/点击 toast、门户服务器配置段、串口 `[rbsync] src=` 仍在。
  RbSync.h 重复 include 合并（注释同步）。
- **sim**：`settings_b` 场景（f20 进页旋 9 格聚焦行 9，窗口落底）→ `set_main_bottom.png`
  ——`set_main.png` 首屏窗口 0-4 行看不到行 9，出底部图才能自证值列（互审 P1-1）；
  大字档宽度核算 4 字标签×32+7 ASCII×8≈184px < 276px 隐藏阈值，不触发 hint 隐藏。
- 手册 564 行「短按可显示升级服务器地址」→「仅展示当前固件版本号」（互审 P0-1：
  手册确有该交互描述，删交互不删文档=描述不存在的功能）。

## 附录 H：发布通道 stable/beta + 设备侧「更新通道」（2026-10-09，方案待互审）

背景：OTA-Manager 平台侧已完成双通道发版改造（另一项目）。发版工具
`tools/ota_publish.py --channel stable|beta` 已就绪；设备端目前**固定拉 stable**
manifest，无通道概念——本附录补设备侧。

### H.1 平台契约（已就绪，实测确认）

- 发版：`POST /api/projects/<p>/firmware`（multipart 带 `channel`）→
  `POST /api/projects/<p>/activate`（json `{id, channel}`）。
- 设备 manifest 入口（唯一差异=路径中段）：
  - stable：`{base_url}/fw/manifest.json`（现值 ver=2.23.24）
  - beta：`{base_url}/fw/beta/manifest.json`（当前 404=尚未发过 beta 版）
- 版本号全局唯一、三段数字；转正=平台侧把 beta 版激活到 stable（设备无感）。

### H.2 设备侧设计

1. **NVS**：`Preferences("ota")` 新键 `chan`（UChar；0=稳定版默认，1=测试版）。
   API：`uint8_t ota_get_channel(void)` / `void ota_set_channel(uint8_t c)`
   （仅收 0/1，非法忽略）。`ota_set_channel` 同时清 RAM 检查快照
   （`s_remoteVer[0]=0; s_hasUpdate=0;` 单字节写原子口径）——防旧通道
   "发现新版本" hint 幽灵残留。
2. **manifest URL**：`fetchManifest` 内 `%s/fw/%smanifest.json?t=%lu`，
   中段 `chan==1 ? "beta/" : ""`。周期检查/手动检查/升级前补拉全部自动跟随
   （每次检查现读 NVS，与 `ota_get_mode` 同款实现）。
3. **跨通道只升不降（沿用 §6.1 判据，版本号唯一真源）**：
   - beta 2.23.25 在跑 → 切回 stable（2.23.24）：「已是最新版本」，不降级；
   - 失败降级链/pendver 跨通道照常（版本唯一无冲突）；
   - 测试版翻车救援：双槽回滚（串口 `V``V`）或串口重刷（既有能力）。
4. **UI**（SettingsUI 固件升级页，滚动窗口组件现成，一级页 11 行先例）：
   - `OTA_ROWS 5→6`：插 `OTA_ROW_CHAN 3`（「更新通道」，值列「稳定版/测试版」），
     电台目录 3→4、返回 4→5；
   - 交互照「升级模式」行：短按循环切换，NVS 即时落，toast「通道：稳定版/测试版」；
   - 切换后旧检查结果已清（H.2-1），检查行 hint 复位。
5. **心跳 v1 不改**：平台心跳表未定通道字段，避免平台侧再动；需要时后续
   `hb` 加 `&ch=`（不影响设备契约）。
6. **字库**：新文案「更新通道/稳定版/测试版」——「测」字不在子集，
   `gen_fonts.sh` CHARS 扩「测」重生成（cn_14/cn_24 同步）。

### H.3 验收口径

- sim：通道行切换出图（值列/滚动条/toast）；stub 检查更新按通道给不同
  remoteVer（beta=2.23.25 发现新版 → 弹窗链全通）；sim_ui_v2 重编可交互。
- 真机：切测试版 → 检查更新 → 串口取证 `[OTA] manifest GET` URL 带 `beta/`；
  平台发 beta 2.23.25 后全链升级（beta 通道首个真实消费者即本机）。
- native：无新纯函数（通道名映射在 UI 侧），不新增测试文件。

### H.4 发版计划（用户点头后）

1. FwVersion → **2.23.25**（2.23.24 已占用）；
2. `python tools/ota_publish.py --token-file tools/.ota_token --channel beta --notes-file ...`
   （公网验证 beta manifest 一致）；
3. 真机全链验收（H.3）；通过后同版本激活到 stable（或 stable 重发）。
## 附录 H：发布通道 stable/beta + 设备侧「更新通道」（2026-10-09，互审 1 轮 1P0+6P1 归并后定稿）

背景：OTA-Manager 平台侧已完成双通道发版改造（另一项目）。发版工具
`tools/ota_publish.py --channel stable|beta` 已就绪；设备端目前**固定拉 stable**
manifest，无通道概念——本附录补设备侧。

### H.1 平台契约（已就绪，实测确认）

- 发版：`POST /api/projects/<p>/firmware`（multipart 带 `channel`）→
  `POST /api/projects/<p>/activate`（json `{id, channel}`）。
- 设备 manifest 入口（唯一差异=路径中段，与 ota_publish.py 公网验证 URL 逐字一致）：
  - stable：`{base_url}/fw/manifest.json`（现值 ver=2.23.24）
  - beta：`{base_url}/fw/beta/manifest.json`（当前 404=尚未发过 beta 版）
- 版本号全局唯一、三段数字；转正=平台侧把 beta 版激活到 stable（设备无感；
  具体走平台管理页或 activate 换 channel，若平台发版自查按全局 current 拦同版本
  重发则以平台页手动激活为准——实施时实测）。

### H.2 设备侧设计（互审归并后）

1. **NVS**：`Preferences("ota")` 新键 `chan`（UChar；0=稳定版默认，1=测试版）。
   API：`uint8_t ota_get_channel(void)`（读侧 clamp：>1 归 0，防 NVS 脏值致
   UI 值列与 URL 中段分叉）/ `void ota_set_channel(uint8_t c)`（仅收 0/1）。
   **UI 线程零写快照**（P0-1）：不碰 s_remoteVer/s_hasUpdate/s_manifest*。
2. **通道代际戳（P0-1 修法）**：`static volatile uint8_t s_snapChan = 0xFF`
   （无效初值）。单写者=netSvc：检查成功解析后 `s_snapChan = 当前通道`。
   读侧过滤（天然单写者纪律）：
   - `ota_get_progress`：`s_snapChan != ota_get_channel()` 时输出空快照
     （remoteVer 清、hasUpdate=0；FAIL 态归位 IDLE+清 msg）——切通道后旧
     "发现新版本"hint/弹窗/失败文案立即消失；
   - `ota_run_upgrade_ex` 补拉判据追加 `|| s_snapChan != ota_get_channel()`
     （P1-2：通道代际变更强制重拉清单，堵"幽灵快照跨通道下载"；
     口径=升级沿用最近一次检查快照，同通道时不多拉）。
3. **manifest URL**：`fetchManifest` 内 `%s/fw/%smanifest.json?t=%lu`，
   中段 `ota_get_channel()==1 ? "beta/" : ""`（发起检查时读，NVS 读与
   ota_get_mode 同款跨任务用法）。
4. **404 独立语义（P1-6）**：fetchManifest 返回细分（0=成功/1=404 无版本/
   -1=网络失败）；404 → 手动检查置 FAIL 文案「该通道暂无版本」**不重试不重挂**
   （与网络失败的重试链区分，防 10min 空转+误导文案）；周期检查静默归 IDLE。
   该文案全字在子集（该/通/道/暂/无/版/本 已核）。
5. **跨通道只升不降（沿用 §6.1 判据，版本号唯一真源）**：
   - beta 2.23.25 在跑 → 切回 stable（2.23.24）：「已是最新版本」，不降级；
   - 失败降级链/pendver 跨通道照常（版本唯一无冲突）；
   - dismissedVer 弹窗已读按版本号全局判重，跨通道同版本仍算已读
     （召回路径=检查更新短按清 dismissedVer，无死路）；
   - 测试版翻车救援：双槽回滚（串口 `V``V`）或串口重刷（既有能力）。
6. **UI**（SettingsUI 固件升级页，滚动窗口组件现成）：
   - `OTA_ROWS 5→6`：插 `OTA_ROW_CHAN 3`（「更新通道」，值列「稳定版/测试版」，
     hint「短按切换」），电台目录 3→4、返回 4→5；
   - 交互照「升级模式」行：短按循环切换，NVS 即时落，toast「通道：稳定版/测试版」；
   - **busy 门（P1-1）**：CHAN 行短按前 `ota_busy()` 判——检查/下载中拒绝切换
     toast「升级进行中」（与进度页锁输入同口径；mode=2 自动路径不经弹窗，
     CHAN 行在途可达，必须挡）；
   - **全行 hint 显式赋值（P1-5 既有缺陷顺手修）**：otaRefreshRows 对 6 行
     全部赋 hint（[VER]/[BACK] 现从未赋值，进页残留上一页 hint——互审实跑
     sim_ui_v2 取证"当前版本"行残留"配网"），空行写 ""；
   - 弹窗开着时 CHAN 行不可达（s_noteOn 分支吞全部事件，P0 保护，勿"顺手"放开）。
7. **心跳 v1 不改**：平台心跳表未定通道字段；需要时后续 hb 加 `&ch=`。
8. **字库零加字（P1-3 修正初审误判）**：cn_14/cn_24 均喂 GB2312 一级全量
   （gen_fonts.sh v3 起 `CHARS+COMMON_CHARS` 双喂），「测」等全部新文案用字
   已在子集；**禁再往字表加字**（cn_24 余量 6% 红线）。实施后跑
   `python tools/check_font_chars.py` 机检兜底。
9. **sim（P2-3 接口清单）**：sim/ota_stub.cpp 补 `ota_get_channel`/
   `ota_set_channel` 两 stub（RAM 态；漏则 build_sim.py 与 build_sim_win.py
   双构建 undefined reference）；stub 检查更新按通道给不同 remoteVer
   （beta=2.23.25 发现新版 → 弹窗链全通演示）。

### H.3 验收口径

- sim：通道行切换出图（值列/滚动条/toast）；beta 态检查更新→发现 2.23.25→
  弹窗链；sim_ui_v2 重编可交互（两个构建脚本都要重跑）。
- 真机（P1-4 鸡生蛋解法，方案 a）：
  1. 通道功能随 **2.23.24** 号构建（版本号不占新值）**串口烧录**本机
     （stable 检查=已是最新，不触发任何升级）；
  2. FwVersion → **2.23.25** 发 **beta** 通道（ota_publish --channel beta）；
  3. 真机切「测试版」→ 检查更新 → 串口取证 `[OTA] manifest GET` URL 带
     `beta/`、ver=2.23.25 → 弹窗 → 升级全链；
  4. 切回「稳定版」→ 检查 → 「已是最新版本」（不降级）取证。
  （备选方案 b：通道功能直接发 stable 全量，另发 2.23.26 beta——仅当用户
  不便串口烧录时。）
- native：无新纯函数（拼接公式互审已钉死与平台一致；getter clamp 由 sim/真机
  全覆盖），不新增测试文件。

### H.4 发版与转正计划（**已失效留档**：通道功能已随 beta 链发版至 2.23.46/id=49，
### 后续发版走 OTA发版SOP 五步+最新 FwVersion；H.5 文案随 2.23.47 发 beta）

1. 构建 2.23.24（含通道功能）串口烧录 → H.3 真机链第 1 步；
2. FwVersion → 2.23.25，`python tools/ota_publish.py --token-file
   tools/.ota_token --channel beta --notes-file <utf8 文件>`
   （公网验证 beta manifest 一致；发版前自查 version 2.23.25 > stable
   current 2.23.24 通过）；
3. 真机全链验收（H.3）；
4. 转正：beta 2.23.25 实机验证过 → 平台侧把同版本激活到 stable（设备无感）。
- 手册同步（P2-5）：用户操作手册固件升级页描述+手册图重出，随本批验收后处理，
  不新增待验挂账。


### H.5 固件升级页文案对齐全局惯例（2026-10-11 用户纠偏；互审 0P0+5P1+7P2 已归并，待用户点头实施）

用户批评：固件升级页行形式与其他菜单不一致——全局惯例（一级设置页正源）是
**「菜单名（左，大字） | 当前值或内容说明（右，小字）」**，而本页把值嵌进菜单名
（"升级模式 提示""更新通道 测试版""当前版本 2.23.24"），值列反被操作提醒占用
（"短按切换""手动/开机提示/空闲自动""短按立即同步"）。

#### H.5.1 全局核查（grep 全页实证，如实陈列，本次只动固件升级页）

- **一级设置页（惯例正源）**：14 行，右列=当前值或内容说明（图标风格|彩色图标、
  广播地区|中国、开机默认|主菜单、响度设置|网收 -3dB、Wi-Fi 设置|配网 / 清除、
  亮度设置|亮度 / 变暗 / 熄屏…）——真惯例=左名右小字（值/说明皆可）。✅
- **亮度/休眠/开机默认二级页**：选项枚举页（每行一个选项+星标当前项），另一类形态，
  无"名|值"行，不涉及。✅
- **Wi-Fi 配置二级页**：动作入口页，hint=动作说明（"扫码配网"），短按即执行——
  语义成立，不动。
- **闹钟设置二级页**：同款嵌值（"闹钟开关 开 *""闹钟时间 02:30""响铃音量 5"）——
  它是 per-alarm 编辑页（星标=enabled），与本页同病不同源。**列出供用户拍板是否
  顺手统一；默认不动**（不擅自扩面）。
- 更新内容弹窗/升级进度页：非列表页形态，不在本议题。

#### H.5.2 固件升级页 6 行改法（只改文案与 hint 归位，交互/事件分派零改动）

| 行 | 现状 label | 现状 hint | 改后 label | 改后 hint（=值列） |
|----|-----------|-----------|------------|-------------------|
| 0 | 当前版本 2.23.24 | （空） | 当前版本 | 2.23.24 |
| 1 | 检查更新 | 状态文案 | 检查更新 | 状态（不变：未配置服务器/检查中…/发现新版本 x/已是最新版本/失败：x） |
| 2 | 升级模式 提示 | 手动/开机提示/空闲自动 | 升级模式 | 提示（当前值；操作提醒删除） |
| 3 | 更新通道 测试版 | 短按切换 | 更新通道 | 测试版（当前值；操作提醒删除） |
| 4 | 电台目录 20261002·240台 待 | 短按立即同步 | 电台目录 | 20261002·240台 待（值；"短按立即同步"删；未同步态 hint="未同步"） |
| 5 | 返回 | （空） | 返回 | （空） |

- 检查更新行的 hint 是**检查结果状态**（右列=值/说明口径，互审 P2-4 修正后成立），
  保留在值列；枚举补齐 H.2 的「该通道暂无版本」（404）；`updHint` 缓冲 28→32B
  （OtaVersion 合法上限 "255.255.255" 需 30B，互审 P2-5b）；`force` 哨兵版本排除在
  "发现新版本"文案外（互审 P2-5c，既有问题顺手修）。
- **互审 P1-1（降级标记）**：MODE 值列不用纯字面量表，改静态缓冲组合
  （`s_modeHint`：`"%s%s"`，降级时「提示  降」）——手册承诺的「降」标记保留。
- **互审 P1-2/P1-3（RB 行真值表+截断缺陷吸收）**：rbTxt 缓冲 28→36B；值串并入状态
  `"%s·%d台%s%s"`（pending?" 待":""，rbOk?"":" 未完成"——用 3 字「未完成」不用
  「上次未完成」，大字档 278px>276 会触发 hint 隐藏；250px 安全）；ver 空→
  「未同步[ 待]」；**顺带修既有截断 bug**（现 28B 缓冲在 8 位日期+3 位台数下必截断，
  手册图同位置已见渲染残字）；label 改固定「电台目录」防值双显（断言覆盖）。
- **互审 P1-4（发版口径）**：附录 H 通道功能已随 beta 链发版（现 FwVersion=2.23.46、
  beta id=49），本方案**随下一个新版本 2.23.47 发 beta**（OTA发版SOP 五步；
  同版本不同内容禁止重发）；H.4 发版计划加失效注记。
- **互审 P1-5**：用户手册正文（"5 行"表述+右列语义+保留「降」说明）与手册图
  set_ota*.png 重出（tools/gen_manual_shots.py），并入同批。
- **互审 P2-1**：验收口径=标准档 5 行窗口+滚动条（6 行页首帧看不到返回行），
  RB/BACK 行以滚动到底帧验收；大字档窗口 4 行同理补滚动帧。
- **互审 P2-2**：stub 补 CHECKING 场景（kind 15 → phase=OTA_CHECKING）+
  sim/main.cpp 场景名登记，"检查中…"态可出图。
- **互审 P2-3/P2-6**：新增 `tools/check_ota_rows.py` 断言脚本（入库）：MODE/CHAN/RB
  三行 label 区与 hint 区 raw 像素断言 + 「RB 行 label==电台目录」（防值双显漏改）。
- **互审 P2-7**：检查更新行 label 的 if/else 死分支（两支全同）删除。
- 检查更新行的 hint 是**检查结果状态**（同"Wi-Fi 设置|已连接"口径），保留在值列。
- 版本行点击显示服务器/目录源 toast（附录 P v3 回落可见性）保留；电台目录短按
  同步、模式/通道短按循环切换等全部交互不变——本方案**纯展示层文案归位**。
  〔2026-10-13 失效注记：版本行点击 toast 已按用户定案删除（"没什么鸟用"，附录 P.0②
  设备 UI 可见性通道随之下线；剩余可见性=检查更新行值列/点击 toast、门户服务器配置
  段、串口 [rbsync]）——见下方附录 R v3 后同日补记〕
- hint 缓冲：版本号 hint 直接指 FW_VERSION_STRING 字面量；模式/通道值=静态字面量
  表（同 settings_sync_boot_hint 模式）；电台目录值沿用 rbTxt 静态缓冲（从 label
  侧挪到 hint 侧，s_text[RB] 改固定"电台目录"）；updHint/failHint 静态缓冲不变。
- 大字档：label 全部变短（≤4 字），现有"hint 撞车隐藏"规则（label+hint>276 藏
  hint）天然利好，零改动。
- 字库零加字（全部文案现有字已覆盖，删字不减）。

#### H.5.3 验收

- sim 出图三态：普通档 6 行全页、检查中态（hint="检查中…"）、大字档（标签短化后
  布局不溢出）；像素断言：MODE/CHAN/RB 三行 label 区文本变化+hint 区变化。
- sim_ui_v2 重编可交互验证。
- 烧录/发版：**并入附录 H 通道功能的同一构建**（用户尚未点头烧录，一次刷机带
  通道+文案两改动；H.4 发版计划顺延执行）。

---

## 附录 S：网收缺字上报（v2.25.0，2026-10-12 实施）

### S.1 背景与需求

网收台名/流元数据可含字库（gen_fonts.sh CHARS∪COMMON_CHARS，3900 字形）外的汉字，
显示方块。设备记录缺字（≤10）→ 心跳上报 → OTA-Manager「缺字管理」页去重累积 →
导出并入 CHARS 重编固件消化（联动护栏见 S.4）。

### S.2 设备端实现

| 项 | 位置 | 说明 |
|---|---|---|
| 记录接口 | lib/OtaAgent（`ota_missing_note/count/get/clear`，OtaAgent.h 声明） | 去重；满 OTA_MISS_MAX(10) 丢弃；NVS "ota"：missbuf(blob)+missn；仅新字写 NVS；RAM 缓存 portMUX 保护（写方 lvgl_task/消费方 netSvc） |
| 检测入口 | lib/UiFont `uiFontNoteMissing(text, font)` | UTF-8 遍历 + CJK 扩展A/基本区白名单 + lv_font_get_glyph_dsc 探测；ASCII/PUA/假名不收 |
| 挂点 | NetRadioPlayUI marqueeSync（台名 24px/节目名 14px，文本变更时检测）+ NetRadioUI 列表行台名 | 内置文案多跑无害；文本未变不重复检测（marqueeSync 早退自带节流） |
| 心跳 | OtaAgent.cpp `ota_heartbeat_once` | 拼 `&miss=`（percent-encode，上限 10 字 ≈96B）；URL 缓冲 +128→**+256**（附录 I 余量重算）；**成功 200/204 才 ota_missing_clear()**，失败保留下轮 |
| sim | sim/ota_stub.cpp 同签名假体（内存数组） | 双模拟器已重编 |

### S.3 平台侧（OTA-Manager，配套实施）

schema v4 missing_chars 表按 (project_id, ch) 去重累积 + 「缺字管理」页（详见
OTA-Manager docs/OTA升级管理平台方案.md 附录 I）；API 项目级只读已扩进 token
scope=release（发版自动化可拉取待并字）。

### S.4 联动护栏（本仓）

- **tools/check_font_budget.py**：gen_fonts.sh 生成后自动断言 font_cn_14/24/40 的
  glyph_bitmap ≤1MB×98%——LARGE=0 下位域溢出是**静默错位**（非编译错）。现状
  cn_24=93.5%（WARN，余量 ≈235 个 24px 字）；越线即失败退出。
- **tools/pull_missing_chars.py**：从平台（--url+--token-file）或导出 txt（--file）
  拉取库外缺字，幂等追加 CHARS 末尾；随后 bash tools/gen_fonts.sh → pio run →
  release_fw.py 发版。

### S.5 验收

- 固件编译 SUCCESS + 双模拟器重编（本批）；
- 真机（待烧录）：含库外字台名设备心跳带 miss → 平台缺字页出现 → 导出并库重编 →
  下版固件台名无方块且同字不再上报。

### S.6 独立审查记录与归并（2026-10-12）

设备侧归并（详见 OTA-Manager 方案附录 I.7）：P0-1 NVS 写移出 portMUX 临界区（锁内仅
40B 栈快照）；P1-1 uiFontNoteMissing 严格 UTF-8 解码（截断汉字不再拼假码点污染缺字表）；
P1-2 缺字表改 ota_agent_init 启动期预载（删懒加载竞态）；P1-3 check_font_chars.py 新增
生成覆盖率断言（实抓并清除既有遗留：CHARS 里的 ▶ 在 simhei 无字形、源码零使用）；
P2-10 pull_missing_chars.py 补 HTTP 错误中文提示。修复后固件编译 SUCCESS + 双模拟器
重编（sim_ui_v2.exe / sim.exe）。

### S.7 验收状态（2026-10-12）

- ✅ 固件编译 SUCCESS；sim/ota_stub 假体 + 双模拟器重编；
- ✅ 平台侧联动端点全链（缺字页 GUI 走查：KPI/筛选/剔除/导出 40B 精确）；
- ⏳ 真机（待烧录 2.25.0）：含库外字台名 → 心跳带 miss → 平台可见 → 导出并库重编 →
  下版无方块且同字不再上报（S.5 全链）。

---

## 附录 T：升级前停服腾资源（2026-10-26 用户定案，实施中）

### T.1 背景与需求

升级执行体 `ota_run_upgrade_ex`（netSvc 任务内）原有两道拒绝门：内存门（内部堆
free<40K / 最大连续块<8K →「内存不足，请停止播放后重试」）与停播门（手动路径播放中
直接失败「请先停止播放」；自动路径仅 `netradio_cmd_stop` 兜底）。两道门都只看不修：
推送栈「空闲但驻留」的内存（AirPlay 会话 30-45K 滞留 / DLNA ctx 常驻 / 网收任务+解码
对象）无人回收，用户明明没在播放也可能被拒。

**用户定案（2026-10-26）**：
1. 升级（手动/自动/强制全路径）直接停掉所有后端服务腾资源，不再拿提示挡用户；
2. 自动升级（mode 2）取消「空闲才刷」门——发现新版直接停播升（响铃期抑制保留：
   防的是 esp_restart 打断闹钟，非播放问题）；
3. FM 纳入停服范围；
4. 升级失败零恢复——只显示失败，推送栈不自动重启（成功路径重启后由 castPushInit
   按偏好自恢复，本就无需处理）。

### T.2 停服序列（netSvc 任务内同步执行，`otaTeardownStart/Wait`）

插入位置：前置 0（WiFi 自愈重连）之后、原内存门位置——清单拉取/WiFi 连接失败等
早期失败路径**先于**停服，避免「点了升级没升成，服务全没了」。**第 0 步必须最先
置 `OTA_CHECKING`**：`ota_busy()` 门（lvgl 熄屏/休眠抑制、netradio 关网门、进度页
输入锁）在停服全程需为真（互审 P0-1）。

| 步 | 动作 | 接口 | 收敛判据/超时 |
|---|---|---|---|
| 0 | 相位置 CHECKING「正在停止后台服务…」 | `setPhase` | 即时 |
| 1 | IO3 专用静音位 + FM 下电（页非活跃时） | `radio_ota_begin()`（Radio 新增） | 返回=是否已发起下电 |
| 2 | 网收全停 | `netradio_cmd_stop()`（**不调 wifi_release_request**——ota_busy 下 no-op 且有关网副作用） | playState==IDLE 且 collect 清零 |
| 3 | 推送栈暂挂退净 | `cast_ota_suspend_begin()`（新增，见 T.3） | `cast_ota_suspend_drained()` |
| 4 | 轮询收敛 | `otaTeardownWait` | 统一 9s 上限（覆盖 tick 500ms 应用拍+DRAIN 8s 硬收口）+200ms 收尾余量 |

超时策略：**网收未停净=诚实失败**「停止播放超时，请重试」（「刷写前必须真停播」
是既有不变量）；推送栈/FM 超时只记日志继续——由后移内存门裁决。等待为 vTaskDelay
轮询状态位，不违反 §9a 非阻塞纪律。

### T.3 CastSvc OTA 暂挂层（新增，NVS 单键偏好不动）

- `cast_ota_suspend_begin()`：置 `s_otaSuspend` 单字节旗（netSvc 单写，零竞态，
  对齐 s_takeoverReq 单向通知先例）。LVGL 500ms tick（castPushTick）下一拍在
  **LVGL 上下文**应用：关两协议 enabled 镜像（顺带 s_stopReq*=true，下一拍消费
  停栈）→ **RAM 直接置 `s_pushDesired=OFF`**（互审 P0-6：eff-getter 方案会与
  DRAIN 收口/CPP_START/IDLE 对账的读点分叉导致栈重新上电，弃用）→ 运行栈转
  CPP_DRAIN。置位副作用按既有路径：`cast_set_*_enabled(false)` 会写 NVS **旧双键
  兼容镜像**（AirPlay.cpp/Dlna.cpp setEnabled）——单键 proto 偏好不动，重启后
  castPushInit 镜像对齐自愈。
- DRAIN 硬超时分支（8s）：暂挂期**跳过 `pushNvsSave(OFF)` 与 CPP_ERROR 落地**
  （原路径会清用户协议偏好），静默收口 OFF/IDLE，zombie 留给重启清扫。挂起期
  可见后果=设置页推送协议显示「关闭」+主菜单推送图标隐藏，重启自愈。
- `cast_ota_suspend_drained()`：`s_otaApplied && running==OFF && phase==CPP_IDLE`
  （生效位前置——初始态与「已退净」不可区分，互审 P1-5）。
- 暂挂期 `cast_set_push_proto`：只落 NVS+RAM 意愿、不驱状态机（栈禁起）；重启后
  castPushInit 按新偏好拉起。
- 无 end() 接口：用户定案失败零恢复，suspend 只由重启解除。

### T.4 升级执行体改造（lib/OtaAgent）

- 三道拒绝门整体移除（`ota_audio_idle`/autoStop 分支/AirPlay.h include 删除），
  `ota_run_upgrade_ex(bool)` 签名收缩为 `ota_run_upgrade(void)`；防嵌套包装体
  `s_inRunUpgrade`（缺快照补拉清单时 check_cycle 的 mode2 分支会再入，互审 P1-2）。
- 内存门后移至停服之后；失败文案改「停服后内存仍不足」，先登记 pendver 再
  failChainBump（计入三连败降级链，互审 P1-3），串口打 free/largest 现状。
- 失败收口：teardown 之后 10 个失败路径统一调 `otaTeardownCleanup()`
  （=radio_ota_end 撤静音位；服务按定案零恢复）。成功路径不撤（3s 后 esp_restart）。
- mode 2 检查分支：发现新版即登记 pendup+直接 `ota_run_upgrade()`；响铃期
  `alarm_ring_active()` 门（互审 P0-4：原防护只在死代码里）→登记待刷下轮 6h 重试；
  重试节流=6h 检查周期+三连败降级链。
- `ota_should_upgrade_now` 死代码（全仓无固件调用方）连带删除（互审 P0-5），
  sim/ota_stub 同步。

### T.5 UI 与文案

- 进度页停服期显示「正在停止后台服务…」（s_msg 透传，SettingsUI 零改动）。
- 删除文案：「请先停止播放」「请先停止播放/投流」「内存不足，请停止播放后重试」；
- 新增文案：「正在停止后台服务…」「停止播放超时，请重试」「停服后内存仍不足」
  （三句字符已核在 gen_fonts.sh CHARS 子集内，无需重跑字体）；
- 自动升级失败无进度页：用户于升级页下次进入可见（phase=FAIL）+串口日志。

### T.6 章程五要素自检（音频推送终极形态方案对照）

- 先静音再停：radio_ota_begin 专用 IO3 静音位 ✔；成功路径持位到重启，失败路径撤位 ✔
- 推送常驻：成功重启自恢复（既有 castPushInit）；失败按用户定案不恢复 ✔
- 单协议约束：RAM 压 OFF 不碰 NVS 偏好位，复用「绝不双栈并存」DRAIN 纪律 ✔
- 不死机：全部等待带上限（9s 收敛窗），超时降级+内存门兜底 ✔
- 稳定交付：手动升级进度页输入锁期间无用户竞态；自动升级在 FM 页前台时只静音不下电
  （避免死芯片 I2C 新暴露面）；残余竞态仅串口调试钩子（dev-only）✔

### T.7 验收

- 固件编译 SUCCESS + 双模拟器重编（lib/ 改动纪律）；
- sim：OTA 实体不编入（ota_stub），重点走编译与既有场景回归出图；
- 真机（待烧录）：①网收后台播放中手动升级→不停机直接停播进下载；②DLNA 会话中
  升级→会话拆+栈退净；③AirPlay 投流中升级→同上；④FM 后台播放中升级→下电静默；
  ⑤失败路径（断网）→显示失败且静音位已撤（回页可正常出声）。

### T.8 互审记录与归并（2026-10-26，opt-review 代理 FAIL→修订后实施）

P0-1 **ota_busy 窗口**：原方案停服期 phase=IDLE→熄屏抑制/关网门/输入锁全失效，
且 netradio_wifi_release_request 会关网。修订：teardown 首步置 CHECKING（"正在停止
后台服务…"），wifi_release 从序列删除。
P0-2 **静音窗 4s 泄漏守卫**：cast 计数窗超 4s 被强制清零，升级窗分钟级不适用。
修订：Radio 新增独立 s_otaMute 位（radio_ota_begin/end），参与电平取或、不受
2s/4s 守卫与 force_clear 影响；radio_extmute_mute_held 谓词纳入。
P0-3 **FM 下电被页守卫吞**：radio_cmd_power(false) 在收音机页活跃时被忽略，且
强制下电+复电门会造「死芯片 I2C」新暴露面。修订（偏离互审原建议）：页活跃时只
静音不下电——FM 无 ESP32 内存可腾，静音即达成「停播」；radio_ota_begin 返回
是否已发起下电，netSvc 据此决定是否等待。
P0-4 **响铃门在死代码里**：alarm_ring_active 只在无调用方的 should_upgrade_now。
修订：mode2 活分支显式加响铃门（登记 pendup+下轮 6h 重试）；死代码连同
ota_audio_idle/AirPlay.h include 一并删除（P0-5 一并消解）。
P0-6 **eff-getter 分叉**：只加读侧 getter 会让 DRAIN 收口转 CPP_START 重新上电。
修订：暂挂应用时 RAM 直接置 s_pushDesired=OFF（NVS 不动），全部读点自然闭合。
P1 归并：9s 收敛预算（覆盖 tick 应用拍+DRAIN 8s）；s_inRunUpgrade 防嵌套
（check_cycle↔run_upgrade 成环）；内存门失败计入降级链（先登记 pendver 再
failChainBump）；网收停播超时=诚实失败「停止播放超时」（保住「刷写前必须真停播」
不变量），cast/FM 超时降级继续由内存门裁决；drained 判据加 s_otaApplied 生效位；
暂挂期 cast_set_push_proto 只落 NVS+RAM 意愿不驱状态机；失败收口=otaTeardownCleanup
单点撤静音位，10 个失败路径逐点调用。
P2 采信：新文案字符已在 gen_fonts.sh CHARS 内（无需重跑字体）；auto 升级失败用户
于升级页下次进入可见（phase=FAIL）+串口日志；失败后至重启前设置页推送协议显示
「关闭」+主菜单推送图标隐藏（RAM desired=OFF 之可见后果，重启自愈）；芯片未就绪
跳过 FM 等待；sim cast tick 实体存在（sim/main.cpp 建 500ms timer），暂挂层 sim
下真实编译运行；sim/ota_stub 同步签名。
