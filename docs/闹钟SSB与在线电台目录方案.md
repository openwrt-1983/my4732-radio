# 闹钟收音机 · SSB patch · 在线电台目录 —— 三功能资源评估与实施方案

> 版本 v2.0（2026-10-02）。v1 经互审（附录 A，3 P0 / 8 P1 / 12 P2 全部采纳）后修订。
> 用户选定三个新功能：① Radio Browser 在线电台目录 ② SSB patch 载入 ③ 闹钟收音机。
> 流程：资源评估 → 本方案 → 互审 → 用户确认 → PC 模拟（出图）→ 烧录验收。
> 本文事实性结论全部经代码/库源码核实，证据以 `文件:行号` 标注。

---

## 0. 资源评估总表（结论：三功能全部可支撑，无硬瓶颈）

| 资源 | 现状实测 | 三功能需求 | 结论 |
|---|---|---|---|
| app 槽 flash | 6.5MB/槽，固件 3.57MB（54.5%，fw_build.log:319） | SSB patch +15.8KB（flash const）、闹钟 +~20KB、目录同步 +~8KB | **余 45%，充裕** |
| 内部 RAM | 开机 int=155K（v2.21.x 实测） | 闹钟无新大对象；目录同步峰值 ~100KB 临时堆（P2-8 顺序纪律：解析→释放→导入） | **可控** |
| PSRAM | 8116K 余 | 无新增常驻 | **无压力** |
| LittleFS | 3.375MB 分区（partitions.csv:9） | 在线目录落 `/cfg/net/` 既有域：≤8 类 × ≤128 台（ConfigTypes.h:19-20），**单类序列化硬限 32768B**（ConfigTypes.h:21），NAS 侧按 ≤30KB 裁剪 | **增量 <300KB，充裕** |
| NVS | 既有 "disp"/"volmap"/"radio"/"netradio"/"wificreds" | 新增 "alarm" 与 "rbsync" 两小命名空间 | **常规** |
| 网络 | netSvc 6h 会话模型（main.cpp:585-666） | 目录同步顺挂该会话 own 归属分支 | **复用** |
| NAS | 群晖 docker nginx，WEBROOT=`/volume2/docker/nginx-ota/web`（nas_deploy.py:30），设备 base_url=`http://192.168.30.100:20001/my4732radio`（OTA方案.md:447） | cron 任务计划 + `<web>/my4732radio/netdir/` 静态产物（现网已是 nginx 静态直出，**无需改 nginx conf**） | **同构扩展** |

**关键架构发现（功能③落点调整的依据）**：用户原设想"门户在线搜台→一键加预置台，设备端零改动"存在网络拓扑硬伤——
- 门户会话期设备 softAP 模式 STA 未连接（WifiProv.cpp:1019-1024；STA 连接入口只有 `/api/save` 试连 :185-188）；
- ESP32 无路由/转发，**手机连 softAP 后无法访问 NAS**；
- 门户期设备自行连 STA 会踩已知雷"带凭据进门户 softAP 不可见"（设备配置门户方案.md:588-594）。

因此功能③修正为：**NAS 定时缓存 + 设备正常联网态（netSvc 心跳会话）自动同步**，网收目录既有 UI 直接展示导入结果。

---

## 1. 功能一：SSB patch 载入（M）

### 1.1 现状与关键纠偏（v1 两处立论错误，互审 P0-1/P0-2）

1. **patch 生命周期**：patch 存芯片 RAM，`setFM()` 内部是 `powerDown()+setPowerUp(FUNC=FM)`（SI4735.cpp:790-801），`setAM()` 在域切换时同样重上电（:765-784）——**任何 AM↔FM 域切换都会冲掉 patch**。库官方示例明示"If you were in AM mode, it is necessary to load SSB patch (every time)"（LCD16x2_ALL_IN_ONE.ino:1037）。**"上电即载一次、三模式共存"不成立**（v1 D6 已反转）。
2. **驱动层缺 `setSSB()`**：现有 bandSwitch 的 SSB 分支只有 `setSSBBfo`（Radio.cpp:923-924），全文件无 `setSSB(usblsb)` 调用——库内 `currentSsbStatus` 恒 0，AM_TUNE_FREQ 的 USBLSB 位永远 0，芯片进不了 SSB 解调（SI4735.cpp:695-698, 2950-2961）。UI 门/BFO/clamp 是真就绪，**驱动层必须补 setSSB**。

### 1.2 设计（v2：按需载入 + 芯片态门）

**载入时机（D6 修订）**：patch 载入钉在 **AM/SSB 域进入路径**，调用点唯一：

```
ensurePatchLoaded()                         // Radio.cpp 新增，radio 任务内执行
  ├─ s_patchLoaded==true → return（芯片已处 patched 态）
  ├─ setI2CFastModeCustom(400000)
  ├─ loadPatch(ssb_patch_content, sizeof(...), 1)   // ~0.7-1.1s，15832B 实测
  ├─ 成功 → s_patchLoaded = true；失败 → false + [radio] 日志（恢复 100kHz 收尾）
```

调用序与库官方示例同构（LCD16x2_ALL_IN_ONE.ino:888-894）：

```
bandSwitch 进入 AM 域 / RCMD_MOD 切 LSB/USB 时：
  ensurePowered → applyBandConfig → ensurePatchLoaded
  → mod==LSB/USB ? s_rx.setSSB(USB?2:1)      // P0-2 补齐：1=LSB 2=USB
  → s_rx.setSSBBfo(s_bfoHz) → tune
```

**`s_ssbReady` 语义改为"当前芯片处于 patched 态"**（运行时变量，不再 const）：
- `loadPatch` 成功 → true；
- 以下路径置 false：`setFM()` 调用点、AM 域重上电分支（离开 patch 态）、`powerDown()` 路径（applyCrossModuleRequests v==0，Radio.cpp:958-965）、`ensurePowered` 的 powerUp 序列前。
- UI `radio_ssb_ready()` 随状态翻转：FM 态下模式菜单选 LSB/USB → 先落 AM 域 → ensurePatchLoaded 载入（**首次进 SSB 付 0.7~1.1s，radio 任务内执行，s_tuneMuted 静音窗口天然覆盖**，Radio.cpp:906-909）→ setSSB → 出声。UI 侧在等待窗口 toast「SSB 载入中…」（唯一 UI 改动）。

**patch 数据进项目**：`tools/gen_ssb_patch.py` 从库 `patch_full.h` 提取 → `lib/Radio/ssb_patch.c`（flash const，sizeof 为准），脚本头注释保留来源与禁商用声明。

**改动面清单**（Radio.cpp）：
1. `s_ssbReady` const → 运行时 bool `s_patchLoaded`（`radio_ssb_ready()` 返回它）。
2. `ensurePatchLoaded()` 新增（含 I2C 提速/恢复收尾——失败路径也必须恢复 100kHz，P2-11a）。
3. `bandSwitch` SSB 分支补 `setSSB(1|2)`（P0-2），置于 setSSBBfo 之前；AM 域进入路径挂 ensurePatchLoaded。
4. `PP_ENTER`（Radio.cpp:1276-1281）SSB 模式分支同样补 setSSB。
5. 置 false 的四处（FM 切换/AM 重上电/powerDown/复电序列）。
6. UI：RadioUiMenu SK_MOD 等待窗口加「SSB 载入中」toast（或顶部横幅），其余零改动。

**验收清单（真机）**：
1. FM 收听 ≥5 分钟 → 切 SW 进 LSB：出声（带一次载入等待），串口可见 patch 载入日志（P0-1 修正对应用例）。
2. LSB/USB 往返切换、BFO 旋转、±10kHz 限幅；切回 FM 再进 SSB（第二次载入路径）。
3. FM/AM 全功能回归（搜台三模式/刻度/RDS 不受影响）。
4. 拔电重上电（复电重载路径）+ 人为 I2C 异常模拟载入失败 → AM/FM 正常、SSB 提示降级不崩。
5. **sim 局限声明**：radio_stub:458 只验标志位，sim 通过不代表驱动层通过，本功能以真机验收为准。

**风险**：

| 风险 | 缓解 |
|---|---|
| loadPatch ~1s 阻塞 radio 任务 | 静音窗口内执行；UI 提示「SSB 载入中」；仅首次进 SSB 付一次 |
| I2C 400kHz 失败残留 | 统一收尾恢复 100kHz（成功/失败都走） |
| applyBandConfig 对 SSB 的带宽设置与库惯例差异 | 真机验收项；必要时切 setSSBAudioBandwidth(表值) |
| patch 禁商用 | 个人设备自用合规；来源声明入脚本注释 |

---

## 2. 功能二：闹钟收音机（L）

### 2.1 现状事实（v2 修正两处）

- 休眠=深睡：prepareForSleep 屏障（SleepTimer.cpp:87-103）→ enterDeepSleep 断电序（:112-184，ext1 GPIO0+GPIO21 ANY_LOW）→ 唤醒=复位重启，setup 顶部 hold 释放（main.cpp:689-707）。
- 全仓库无 timer wakeup；深睡前无电量检查。
- **时间基准（P1-4 修正）**：`configTzTime` 只在 netSvc 会话 WL_CONNECTED 分支执行（main.cpp:610-619），**开机未联网时 TZ 保持 UTC**；RDS CT 只写 UI 快照不写系统时间（Radio.cpp:638-645），真实第二时间源是天气页 settimeofday（Weather.cpp:351-354）。时间有效性口径复用 `timeValidNow()`（Weather.cpp:147-151）。
- FM 出声时序：radio_init（探测 ~1s）→ 收音机页 create（内含 `radio_cmd_page_enter`，RadioUI.cpp:1260）→ PP_ENTER → 200ms → 功放开。
- **亮度（P1-2）**：brightness_init 起步灭屏（Brightness.cpp:18-24），恢复只发生在 BootAnim 渐亮回调（BootAnim.cpp:53-57）——跳过 BootAnim 的路径必须显式补背光。
- 设置页一级菜单 7/8 行（SettingsUI.cpp:50, 263-266）——加「闹钟」占**最后一个行位**（P2-7）。

### 2.2 设计

#### 2.2.1 存储与设置 UI

新增 NVS 命名空间 `"alarm"`（ver 门 + 字段即时提交）：

| 字段 | 类型 | 默认 | 说明 |
|---|---|---|---|
| `ver` | u8 | 1 | 版本门 |
| `en` | u8 | 0 | 总开关 |
| `hh`/`mm` | u8 | 7:00 | 触发时刻（本地时间） |
| `days` | u8 | 0x7F | **每周 7 位掩码**（P0-3/D2 修订；v1 只暴露 0x7F=每天 / 0=仅一次，触发即 en=0） |
| `vol` | u8 | 18 | 响铃目标音量（全局 0-31 档，**独立于日常音量记忆**，见 2.2.3） |
| `snooze` | u8 | 5 | 贪睡分钟（档位 1/5/10） |
| `lastFireTs` | u32 | 0 | 上次实际触发时刻（epoch 秒，P0-3 修订：时刻比较用） |

设置入口：设置菜单一级新增「闹钟」（第 8 行，占满）→ 二级页：`开关 关/开`、`时间 07:00`（**新增双字段 ADJ 组件**：拨轮调时/按拨轮切时↔分，P2-7——按新组件评估而非复用单值弹窗）、`重复 每天/仅一次`、`响铃音量`、`贪睡 5 分钟`。
- 开关置 ON 时若时间无效（epoch 越界或 TZ 未设）→ **当场拒绝开启 + 红字提示「时间未同步」**（P1-4：深睡路径 toast 无渲染窗口，提示必须在设置时给）。

#### 2.2.2 臂闹钟（深睡入口，P2-2 补 disable 分支）

`SleepTimer` 新增统一入口 `sleep_timer_deep_sleep_after(uint32_t sec)`（P2-1：贪睡/自动停/定时休眠唯一深睡通道）：

```
bool sleep_timer_deep_sleep_after(sec)
  ├─ s_inBarrier || ota_busy() → return false        // P1-3 门：OTA/会话期拒睡（贪睡路径遇此保持响铃，5s 重试）
  ├─ prepareForSleep()                                // 既有屏障
  ├─ sec>0 ? esp_sleep_enable_timer_wakeup(sec*1e6)
  │        : esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER)   // P2-2：清残留目标
  ├─ ext1 两脚照旧
  └─ esp_deep_sleep_start()
```

`alarmArmCalc()`（闹钟模块纯逻辑，native 可测）：读 NVS + getLocalTime → 下次触发时刻 `nextTrigTs`（过点+24h；days 掩码择日）→ `nextTrigTs > lastFireTs + 60` 才算有效臂期（**P0-3：时刻比较非日期比较**——7:10 停止后当晚深睡仍会臂明天 7:00，「每天」成立；深睡 24h 多臂零耗电增量，"防夜间循环"是伪需求）。
时间无效判据（P1-4）：epoch 在 `WX_TIME_MIN/MAX` 区间内 **且** TZ 已设置（setup 早期 `setenv("TZ","CST-8",1); tzset();` 显式置位——与 configTzTime 幂等共存）。
系统时间不可用时：不臂 timer + 串口 `[alarm] not armed (time invalid)`。

#### 2.2.3 唤醒判定与响铃流程

main.cpp:691 唤醒分支扩展（P2-3：改用 `esp_sleep_get_wakeup_causes()` 位图，多源同时唤醒不丢源；hold 释放序列合并为"非 UNDEFINED 即执行"）：

```
causes & BIT(ESP_SLEEP_WAKEUP_TIMER)    → hold 释放 + g_alarmBoot = true
causes & BIT(ESP_SLEEP_WAKEUP_EXT1)     → hold 释放（现状）
```

setup 后续差异（g_alarmBoot 时）：
1. **跳过 BootAnim 但补背光**（P1-2）：`app_ui_init(&radioPage)` 直上收音机页 + 显式 `brightness_apply(brightness_get())`（BootAnim 不跑无人渐亮）；响铃期屏蔽 `brightness_autooff_tick()`（P2-4，防无人操作黑屏）。
2. **强制 FM**（P2-5）：不恢复 NVS 上次波段（可能停在 SW/LSB），radioCreate 后显式 `radio_cmd_mod(MOD_FM)` 落 VHF 段并取回 FM 记忆频率；**无网/无凭据也必须能响**（响铃不依赖网络）。
3. **音量斜坡走独立通道，不进 volmap 真源**（P1-1 修订：斜坡中间值会被 prepareForSleep 的 volmap_flush/RadioUI 离页 flush 固化成日常音量）：Radio 新增响铃覆盖音量（`radio_cmd_ring_vol(level)`，只改芯片音量不碰 volmap），30s 线性 0→alarm.vol（**步进周期 <1.5s**，避开防抖窗）；响铃结束（停止/贪睡/自动停）撤销覆盖、恢复 `volmap_get()`。贪睡轮次（P2-12b）：斜坡缩至 10s。
4. 响铃 UI（D1）：收音机页**顶部横幅**「⏰ 闹铃中 · 单击/旋转=贪睡 双击/长按=停止」，排版避开顶栏四块（y≥26 起，RadioUI.cpp:1267-1345 顶栏之下）。
5. `g_alarmBoot` 只标"本次开机来源"；响铃态是独立运行标志 `s_ringActive`，停止即清（P2-12a）。

#### 2.2.4 贪睡/停止/开机态兜底状态机（P0-3 + P2-6 修订）

```
响铃态（s_ringActive）
  ├─ 单击/旋转拨轮 → 贪睡 5min：sleep_timer_deep_sleep_after(300)
  │                   （遇 ota_busy → 保持响铃 5s 重试，P1-3）
  ├─ 双击/长按 → 停止：s_ringActive 清 + ring_vol 撤销 → 正常使用
  ├─ 10 分钟无人管 → 自动停止 → sleep_timer_deep_sleep_after(alarmArmCalc() 有效则臂，否则不臂)
  └─ 写 NVS lastFireTs = now（触发时刻）
开机态兜底（P2-6 采纳）：lv_timer 1s 级检查 en && !s_ringActive &&
  localtime == 设定 hh:mm && |now-lastFireTs|>60 → 直接进入响铃态（同一套横幅/斜坡/贪睡交互，
  差异=不深睡、响完自动停 10min 后只是撤销横幅）。兜住：整夜开机、OTA/看门狗复位后 timer 已消耗、
  "闹钟时刻设备开机"所有场景。
```

#### 2.2.5 与既有机制的关系（P1-3 修订口径）

- 定时休眠到点 → `sleep_timer_deep_sleep_after(0)`（不臂 timer）→ 闹钟 arm 计算在此入口统一做（enterDeepSleep 内部 `alarmArmCalc()` 有效则 enable timer）。
- **响铃会话抑制 OTA 自动升级**：`ota_should_upgrade_now()` 加"响铃中"条件（mode2 只检查+提示不刷写，P1-3——否则升级 esp_restart 会无声打断响铃且当天闹钟丢失）。
- 贪睡/自动停深睡走 deep_sleep_after 的 ota_busy 门，不绕过既有保护（sleep_timer_tick 的 ota_busy 禁用只保护定时入口，不够）。
- OTA pending-verify 回滚链：深睡唤醒=复位，既有口径不变；串口烧录 GPIO3 纪律不变。

### 2.3 验收清单（真机）

1. 设 2 分钟后闹钟 → 定时休眠 → 到点自动亮屏（有背光）响铃，FM 出声 30s 渐强，日常音量在响铃前后不变（P1-1 对应用例）。
2. 贪睡：单击 → 5 分钟后再响（第二响斜坡 10s）。
3. 停止：长按 → 正常使用，横幅消失，音量恢复。
4. **跨日用例（P0-3 对应）**：7:00 响铃停止 → 当晚 23:00 设 1h 休眠 → 次日 7:00 再次响铃。
5. 深睡中拨轮按压唤醒 → 正常开机（ext1 与 timer 共存；恰逢两源同时触发也不丢闹钟判定）。
6. 断网（NTP 失败）→ 设置页拒绝开启闹钟并提示；联网后开启成功。
7. 响铃期 OTA 有新版本（mode2）→ 只提示不刷写，响铃不受扰。
8. 开机态兜底：整夜开机（不深睡）→ 次日 7:00 照样响铃。
9. 响铃 10 分钟无人管 → 自动深睡（次日闹钟仍臂上）。

### 2.4 风险

| 风险 | 缓解 |
|---|---|
| 深睡 RTC 走内部 RC（无外部 32.768k），长期漂移 | 闹钟分钟级精度；每次深睡入口重算臂期即自校正 |
| 双字段时间 ADJ 是新组件 | sim 出图先行验证交互 |
| 开机态兜底检查的电量开销 | 1s 级纯内存比对，可忽略 |

---

## 3. 功能三：Radio Browser 在线电台目录（M）

### 3.1 落点

```
api.radio-browser.info（国内直连不稳）
   │  每天 04:00 群晖任务计划：python3 脚本（标准库 only，自定义 UA + CA 注意，P2-10b）
   ▼
NAS <WEBROOT>/my4732radio/netdir/{manifest.json, cat_N.json}
   （现网 docker nginx 静态直出，零 conf 改动；P2-10a：非 sample 里的 /srv 路径）
   │  HTTP GET（netSvc 6h 会话 own 归属分支内顺带，P2-9：借用态只挂 pending 位）
   ▼
设备 lib/RbSync：manifest.ver 与 NVS 比对 → 变了才逐类拉取 → configNetImportCat 同 catId 整类覆盖
   → 设备网收页/门户既有 UI 直接展示（零新增播放侧 UI）
```

### 3.2 NAS 侧设计

**tools/rb_fetch.py**（本地开发 + nas_deploy 通道部署）：
1. 抓 `https://de1.api.radio-browser.info/json/stations/search?...`（多镜像轮询 + 3 次重试 + 自定义 User-Agent；**失败保留上次产物**）。
2. 过滤：`lastcheckok=1`；`url_resolved` ≤160B（CFG_URL_MAX）否则丢弃；**name 按 UTF-8 码点边界截断 ≤48B**（P1-7：字节中切多字节序列 → 设备端整类拒绝）；clickcount 降序、同名同 URL 去重。
3. 分类（D4）：`华语热门`（≤120）+ `国际热门`（≤120）——**单类序列化按设备口径预算 ≤30KB**（P1-6：设备硬限 CFG_CAT_BYTES_MAX=32768，128 台满配 ~31.7KB 贴线，id 位数增长即 413；120 台 + 名字/URL 实测控制在 ~24-28KB）；脚本产出后按同公式自检，超限砍 clickcount 末位。
4. 产物：`manifest.json` `{"ver":"20261002","cats":[{"name":"华语热门","file":"cat_1.json","count":120},...]}` + `cat_N.json` `[{"name","url"}]`。

### 3.3 设备端设计（lib/RbSync，~180 行）

`rb_sync_once()`：netSvcCycle OTA 检查后调用（仅 own 归属分支，main.cpp:625 同纪律）：
1. `GET {base_url}/netdir/manifest.json`（5s 超时；base_url 复用 OTA 配置含 `/my4732radio` 前缀）。
2. ver 相同 → 结束（一 GET 成本）；变了 → 逐类 GET。
3. **内存顺序（P2-8）**：解析到 NetStationRec 数组 → `doc.clear()` + body String 释放 → 再调导入（峰值 = max(解析期, 导入期) 而非叠加）。
4. **逐条自检**（P1-7）：长度/URL 前缀 http(s)/UTF-8 合法性，非法丢弃计数 `[rbsync] skip N invalid`——把"整类失败"降为"部分导入"。
5. **同 catId 整类覆盖导入**（P1-5 修订：`configNetImportCat(已有catId)` 本身就是整文件重写含类名替换，ConfigStore.cpp:1262-1265——**不做"先删后导"**，删类会移位类序导致网收页"上次台"错类，且有删后导失败=目录消失窗口、"最后一个类不可删"陷阱）：
   - 首次（NVS 无 rbCatId 或该 id 已不存在，`configGetNetIndex` 确认）：`catId=-1` 新建，回写 NVS；
   - 后续：直接 `configNetImportCat(rbCatId, ...)` 覆盖（NAS 删台由覆盖语义天然同步）；
   - **CAS base（P1-8）**：紧邻调用前 `configNetVersion()` 取 base，`CFG_E_CONFLICT` → 重读重试一轮；成功后 `netradio_catalog_reload()`。
6. 类位上限防御（P1-5 补）：在线类固定 2 位；`configAddNetCat` 报 cats full 时日志降级（用户自建类占满 8 位时不强占）。
7. 手动触发（D5）：otaConsumeCommands 位图加 RB_SYNC 位，**只在 own 分支消费且失败不清位**（P2-9：网台长播借用期推迟同步是已知行为，设置行显示"待同步/上轮结果"）。设置菜单（一级菜单空间紧张，见 2.2.1——**「电台目录」行放二级**：固件升级页或独立二级页显示 `版本/台数/上轮结果` + 立即同步）。

### 3.4 验收清单

1. NAS 跑脚本 → `http://192.168.30.100:20001/my4732radio/netdir/manifest.json` 可见产物。
2. 设备 6h 会话后网收页出现「华语热门」「国际热门」，选台可播，`[rbsync]` 日志完整。
3. NAS 改 ver → 下轮自动同步；**NAS 侧删台 → 设备端该台消失**（覆盖语义验证）。
4. 构造超长名/坏 URL 条目 → 设备端跳过该条，其余正常导入。
5. 抓取失败（断外网）→ 旧产物保留、设备零动作。
6. 无 NAS（5s 超时）→ 会话其余步骤（对时/心跳/OTA）不受影响。
7. check.js 115 用例回归（门户路径零改动确认）。

### 3.5 风险

| 风险 | 缓解 |
|---|---|
| 上游镜像不可达 | NAS 保留上次产物；设备 ver 不变零动作 |
| 台 URL 失效率高（免费目录固有） | clickcount Top + hidebroken；设备断供看门狗已有 |
| 网台长播期同步推迟（借用态） | 已知行为，设置行可见"待同步"；响铃/空闲期自然补上 |
| 用户自建类占满 8 类位 | RbSync 检测 cats full 降级日志，不强占 |

---

## 4. 实施顺序与批次

| 批次 | 内容 | 验证手段 | 新 UI |
|---|---|---|---|
| 第一批 | SSB patch（§1） | 编译 + native 回归 + **真机验收为主**（sim 局限已声明） | 「SSB 载入中」提示 |
| 第二批 | 闹钟（§2） | native（alarmArmCalc/状态机纯逻辑）+ **sim 场景出图**（设置页/双字段 ADJ/响铃横幅）+ 真机 | 设置页+横幅 |
| 第三批 | 在线目录（§3） | NAS 脚本本机验 + native（ver 比对/过滤纯逻辑）+ 真机 + check.js 回归 | 设置二级行 |

三批独立可分批烧录；sim 场景在互审吸收后一并实现出图交用户确认。

## 5. 决策点（请用户拍板；§ 互审后修订）

| # | 问题 | 建议（v2） |
|---|---|---|
| D1 | 响铃 UI：横幅 vs 全屏 | **横幅**（互审附条件：几何避开顶栏、响铃期屏蔽自动熄屏、起床补背光——均已入设计） |
| D2 | 重复模式 | **每天/仅一次**；字段定为 7 位掩码留扩展（互审修订） |
| D3 | 闹钟源 v1 | **只做 FM**（起床强制 FM、无网必响已入设计） |
| D4 | 在线目录分类 | **华语热门 + 国际热门 各 ≤120 台**（≤30KB 设备口径预算） |
| D5 | 「电台目录」设置行 | **加**（放二级页：版本/台数/上轮结果/立即同步——语义按"请求同步，借用期推迟"） |
| D6 | SSB 载入时机 | ~~上电即载~~ → **进入 SSB 按需载入**（互审 P0-1 反转：patch 随 AM↔FM 域切换失效，首次进 SSB 付 ~1s + 「载入中」提示） |

## 6. 附录 A：互审记录（v1→v2，全部采纳）

**结论：NEEDS-REWORK → 本 v2 即返工产物。** 互审代理（ds4pro）抽查 12+ 源码文件后：

**P0（3 条，全部采纳）**
- P0-1 patch 生命周期模型错误：`setFM/setAM` 域切换重上电冲掉 patch（SI4735.cpp:765-801），库官方示例即"每次进 SSB 重载"（LCD16x2_ALL_IN_ONE.ino:1037）→ §1.2 重写为按需载入 + `s_patchLoaded` 芯片态门，D6 反转。
- P0-2 驱动层缺 `setSSB(usblsb)`：`currentSsbStatus` 恒 0，USBLSB 位永不置位（SI4735.cpp:695-698）→ bandSwitch/PP_ENTER 补 setSSB 调用。
- P0-3 `lastFire` 日粒度守卫使"每天"闹钟次日不响 → 改 `lastFireTs` epoch 时刻比较（next > last+60 才臂），days 改 7 位掩码。

**P1（8 条，全部采纳）**
- P1-1 响铃斜坡被 volmap_flush 固化成日常音量 → 响铃音量走独立覆盖通道（不进真源），步进 <1.5s。
- P1-2 跳过 BootAnim 未补背光=黑屏响铃 → 起床路径显式 brightness_apply。
- P1-3 响铃期 OTA 自动升级会 esp_restart 打断响铃；贪睡深睡入口绕过 ota_busy 门 → deep_sleep_after 统一入口 + 响铃期抑制自动升级。
- P1-4 TZ 开机未设（configTzTime 只在联网分支）→ setup 早期 setenv TZ + timeValidNow 口径 + 设置时拒绝开启。
- P1-5 "先删后导"有害（类序漂移/删后导失败窗口/末类不可删陷阱）→ 同 catId 整类覆盖（configNetImportCat 已有 catId 即 rewriteCat 全替换）。
- P1-6 单类字节账错：设备硬限 32768B 非 40KB，128 台贴线 → NAS 侧 ≤30KB 预算（120 台）+ 脚本自检。
- P1-7 一条坏数据整类拒绝（UTF-8 中切/URL 截断）→ NAS 码点边界截断 + 设备逐条过滤降级。
- P1-8 CAS base 漏传 → configNetVersion() 紧邻读取 + CONFLICT 重试 + netradio_catalog_reload()。

**P2（12 条，采纳要点）**：deep_sleep_after 统一 API；不臂时显式 disable timer 源；esp_sleep_get_wakeup_causes 位图防丢源；响铃期屏蔽 autooff；起床强制 FM；开机态 1s 兜底检查；设置页 8/8 满位与双字段 ADJ 新组件评估；内存峰值顺序纪律；借用态"立即同步"pending 语义；NAS 真实路径/UA/CA；I2C 时钟恢复收尾+patch 15832 实测+s_tuneMuted 对齐；g_alarmBoot 与响铃态分离/贪睡斜坡/横幅排版/app_ui_init 直上/探测失败降级提示。

**对 v1 事实误述的更正**：patch 实测 15832B（15856 是库上限值）；"bandSwitch SSB 分支已写好"实为只有 setSSBBfo；RDS CT 不写系统时间；NAS 现网为 docker nginx WEBROOT 非 sample 的 8088//srv。

## 7. 附录 B：实施状态（v2.0 代码落地，2026-10-02）

**全部三批已实施 + PC 验证通过，待用户看 sim 图确认后烧录。**

| 批次 | 落地文件 | 验证 |
|---|---|---|
| SSB（§1） | tools/gen_ssb_patch.py → lib/Radio/ssb_patch.c/.h（15832B）；Radio.cpp（s_patchLoaded/s_chipMode 镜像 + ensurePatchLoaded + bandSwitch/PP_ENTER setSSB 补齐 + powerDown 三处 chipMarkReset + ring 音量旁路）；Radio.h（radio_ssb_enabled）；RadioUiMenu.cpp（SK_MOD 门改 enabled + 「SSB 载入中」toast）；radio_stub（radio_ssb_enabled 镜像） | 固件编译 SUCCESS；sim 全路径 stub 侧既有回归零破坏 |
| 闹钟（§2） | lib/AlarmClock/（Logic 纯逻辑 + 主模块 NVS "alarm" + 响铃态机）；SleepTimer（deep_sleep_after 统一入口 + timer 源 enable/disable + tick 到点挂 alarm_arm_calc）；main.cpp（TZ 早期 setenv + wakeup_causes 位图 + 闹钟唤醒跳 BootAnim/补背光/强制 FM + 1s 兜底 tick + 响铃期禁 autooff）；OtaAgent（响铃期抑制自动升级）；SettingsUI（闹钟页 6 行 + 双字段时间 ADJ + 音量 ADJ；一级菜单 8/8 满位）；RadioUI（响铃横幅 y=26 + 手势分流 单击/旋转=贪睡 双击/长按=停止）；Radio（RCMD_RING_VOL 覆盖通道） | native test_alarm_logic 9 用例 PASS；sim 场景 alarmset/alarmadj/alarmvol/alarmring 像素断言 PASS |
| 目录（§3） | lib/RbSync/（Logic 过滤纯逻辑 + 主模块 manifest 比对/逐类覆盖导入/CAS 重试/逐条过滤）；main.cpp netSvcCycle 挂接；SettingsUI 固件升级页加「电台目录」行（6 行）；tools/rb_fetch.py（单次全量抓取按语言分桶 华语/国际，v1.1 修两类重复） | native test_rb_sync PASS；rb_fetch.py 实跑成功（20 台/类验证，产物 100% 过设备端校验器，重叠 0）；check.js 门户路径零改动 |

- native 全量 **129 用例全绿**（含新增 alarm 9 + rb_sync 5）。
- sim 出图（sim/out_alarm/）：alarmset.png（闹钟设置页）/ alarmadj.png（时间双字段 ADJ）/ alarmvol.png（响铃音量 ADJ）/ alarmring.png（响铃横幅+手势提示）/ setota.png（固件升级页含电台目录行）。
- NAS 侧部署（烧录验收通过后）：`python3 rb_fetch.py --out /volume2/docker/nginx-ota/web/my4732radio/netdir` + 群晖任务计划每日 04:00。
- 待办（真机验收后）：AGENTS.md 挂账更新（SSB patch 已载入）、gen_fonts.sh 检查新字（闹钟/铃/贪/睡 等已入 CHARS？烧录前跑 check_font_chars.py 确认）。
