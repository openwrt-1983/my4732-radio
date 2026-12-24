# UI 风格统一 + 换肤方案（v1.3，互审修订版）

> 状态：**D1 拍板（2026-10-10）：换肤体系（月银亮肤 2026-10-10 验收判死，v1 三套暗底）**；D2~D5 按建议默认执行（§6）。
> **v1.3（2026-10-10）：互审修订**——opt-review-sol 调度失败切 ds4pro 备用链，结论 PASS-WITH-NITS（2P0+9P1+8P2），**全数采纳**：P0 拆 P0a/P0b 两步、补全量色值映射表与四皮肤全槽矩阵、字色规则拆 1a/1b 闭环月银反例、图窗边框/位图资产定调恒定、设置入口连带清单化。
> 待办：用户确认 → sim 出图 → 逐页点头才动代码。
>
> 范围：全仓 UI 视觉层（色板 / 字体 / 圆角 / 边距 / 组件样式 / 皮肤切换）。**不碰任何交互逻辑、状态机、NVS 键语义、性能结构**。

---

## 1. 背景与目标

设备：LilyGo T-Display S3，ST7789 **320×170**（RGB565）横屏，LVGL 9.x，拨轮交互。
资源实测（2026-10-10）：固件 4,717,136B（4.50MB）/ app 槽 6.25MB（**余 ~1.75MB**）；Flash 16MB 双 OTA 槽 + LittleFS 3.375MB；PSRAM 8MB（LVGL 池）；内部 RAM 紧张（网收场景堆碎片化史）。
现状：同一台设备上并存**两套主题**（播放页青色系 / 系统页琥珀系），色板被复制 **8 份**，选中态 4 种机制、Toast 3 种形态、弹窗 2 种、圆角 8 种取值——页面切换时视觉整体跳变。

目标：
1. **一套全局组件规范**：任何页面同一套骨架/组件形态（面板、选中态、弹窗、Toast、滚动条、标题）；
2. **配色皮肤化**：玄金（默认）/ 沧青（全青）/ 鎏金（全金）/ 月银（亮色）四套内置，设置页切换，换肤不重启；
3. **高端大气**：克制的 HiFi 气质，不靠花哨靠层次；
4. **不影响现有功能**：已真机验收的视觉资产（瀑布热力图、刻度尺、轮盘、山脊线等）最大保留；
5. **消灭 8 份色板**：建立唯一样式真源 + 皮肤表，改一处全局生效。

---

## 2. 现状盘点（证据清单，互审已逐条复核属实）

### 2.1 色板复制 8 份，无共享真源

| 色系 | 副本 | 定义位置 |
|---|---|---|
| 青系 | ① | `lib/RadioUI/RadioUiPriv.h:21-38`（四文件私有头） |
| 青系 | ② | `lib/NetRadioUI/NetRadioUI.cpp:44-54`（同值复制） |
| 青系 | ③ | `lib/NetRadioUI/NetRadioPlayUI.cpp:34-44`（加 `PCOL_` 前缀再复制，防链接冲突的铁证） |
| 青系 | ④ | `lib/WeatherUI/WeatherUI.cpp:51-60`（同值+2 新色） |
| 琥珀系 | ⑤ | `lib/MainMenu/MainMenu.cpp:40-44` |
| 琥珀系 | ⑥ | `lib/SettingsUI/SettingsUI.cpp:49-54` |
| 琥珀系 | ⑦ | `lib/WifiProvUI/WifiProvUI.cpp:30-35` |
| 琥珀系 | ⑧ | `lib/BootAnim/BootAnim.cpp:31-35`（底色/黄/灰名又各不同） |

另有散落字面量：`AppUI.cpp:109-128`（占位页 4 色裸写，含全仓唯一小写 `0x8888a0`）、`sim/main.cpp:114`（手抄 COL_CYAN 并注释"真机同款"）。全仓 **0 处 lv_style/lv_theme 定制**，全部逐对象 `set_style_*` 硬编码；全仓 `lv_color_hex` 约 249 处、分布于 13 个 UI 文件（互审量化）。

### 2.2 主题割裂（用户感知到的"不统一"根源）

| 维度 | 青系（RadioUI/NetRadioUI/WeatherUI） | 琥珀系（MainMenu/SettingsUI/WifiProvUI/BootAnim） |
|---|---|---|
| 屏底 | `0x000000` 纯黑 | `0x101018` 深蓝黑（BootAnim 又是 `0x0D0F16`） |
| 强调色 | 青 `0x00D8F0` | 琥珀 `0xFFB300` |
| 正文/弱字 | `0xD0D0D0` / `0x607078` | `0xFFFFFF` / `0x8888A0` |
| 菜单面板 | **白底 `0xFFFFFF`** + 灰边 | **暗底 `0x1A1A26`** + 暗金边 |
| 选中态 | **蓝底 `0x1064C8` 白字** | **暗金底 `0x7A5A16` 亮字** |
| 滚动条 thumb | 青 | 暗金 |

### 2.3 同名不同值 / 同功能不同值

- **同名不同值**：`COL_AMBER` = `0xFFB300`（4 处）但 `RadioUiPriv.h:34` = `0xC0A040`；`COL_FG`/`COL_DIM`/`COL_YELLOW` 各多值。
- **红色 5 种**：`0xE05050`/`0xE05A5A`/`0xFF6B6B`/`0xFF6060`/`0xD03030`。**绿色 4+ 种**。**黄色 5 种**。
- **孤儿宏 ×2**：`COL_VALBG`（RadioUiPriv.h:29）、`TCOL_SELBG`（RadioUiTools.cpp:30，互审新发现）——均无使用，P0a 删除。

### 2.4 组件层四分五裂

- **选中态 4 种**：蓝底反白｜亮暗双蓝（NetRadio 非焦点 `0x083264` 独此概念）｜暗金底亮字（Settings）｜缩放+混色（MainMenu 卡片）。
- **Toast 3 种**：深灰底面板（RadioUI.cpp:1958-1973）｜纯金文本无底（SettingsUI.cpp:198-200）｜无 toast（NetRadio）。
- **弹窗 2 种**：白底青 2px 边 radius 6 vs 暗底金 1px 边 radius 8。**圆角 8 种取值**（0/1/2/3/4/6/8/12）。**滚动条 2 套**。
- RadioUI 白面板菜单代码被 `NetRadioUI.cpp:1527-1610` 整段复制；顶栏在 `RadioUI.cpp:1650-1768` 与 `NetRadioUI.cpp:1350-1410` 双份实现。

### 2.5 字体层不一致（含 2 个真 bug，互审复核属实）

- **bug ①**：`NetRadioUI.cpp:1364-1365` 顶栏时钟 mono16 设完即被 m16 覆盖（秒跳抖动，违背 §26）。
- **bug ②**：`SettingsUI.cpp:1685` OTA 百分比挪用 `font_cn_40`（台标专用子集，字符集一改出方块）；改 m48 须 sim 复核布局（label y=44 + m48 行高 ~57 > 进度条 y=100，有压条风险）。
- 「弹窗数值」三种字体（m48/m24/cn24）；「页标题」混用且对齐不一；「时钟」全仓 6 种字体。

### 2.6 基建缺失

- 无 lv_theme 定制、无共享样式层；320×170 在 `src/main.cpp:49-50`（DISP_W/H）+ sim 两文件约 11 处字面量（sim 帧缓冲尺寸字面量替换价值低可豁免）。

---

## 3. 设计方向（D1 已拍板：换肤体系）

### 3.1 决策过程

评估过全青/全金/双色语义三个单一定色方向（全青推翻 4 个琥珀页、全金正面推翻像素级校准资产、双色成本最优）。**用户拍板：不做单选——组件规范统一为一套，配色以皮肤切换，全青、全金、双色、亮色均以内置皮肤支持。**

### 3.2 体系结构：规范恒定 + 配色皮肤化

- **恒定层（不随皮肤变）**：组件形态、字体层级、圆角三档、状态灯三色（红黄绿"灯"语义）、**科学色标**（瀑布热力 8 段、天气糖果色、台标哈希 12 色、QR 黑白、指针橙、刻度尺资产组、LED 槽色）、**深色图窗**（§3.4 规则三）、BootAnim（开机仪式页恒定暗底，`src/main.cpp:996` 仅跑一次）。
- **皮肤层（随皮肤变）**：中性三阶（bg/panel/panelHi）、文字三阶（fg/fg2/dim）、品牌强调（brand/brandDim/brandMute）、数据强调（data/dataHi/dataDim）、**山脊渐变 ridge[6]**（v1.3 定调：随皮肤参数化，鎏金=金阶、月银=同玄金青阶（图窗内不受亮底影响）；瀑布 8 段因热力语义保持恒定——两者不再矛盾，图窗断言口径=「图窗底与瀑布恒定、山脊按皮肤表」）。
- 换肤只改"颜色"不改"结构"——任何皮肤下页面布局同构（**唯图窗容器见 §3.4/P1.6 注**：频率窗为新建容器，属一次性结构变更，非皮肤差异）。

### 3.3 皮肤集（v1 内置三套，全槽初值见 §4.1.2）

| 皮肤 | 底色家族 | 气质 | 备注 |
|---|---|---|---|
| **玄金**（默认，id 0） | 暗底 `0x101018` | 黑金 HiFi 双色语义（金骨架+青数据） | 层次最丰富 |
| **沧青**（id 1） | 暗底 `0x060A0E` | 示波器/仪器风（亮青骨架+青数据，明暗阶分层次） | 全青 |
| **鎏金**（id 2） | 暖黑 `0x120E08` | 复古暖金指针风（金骨架+琥珀数据） | 全金 |

> **月银亮肤判死（2026-10-10 用户验收）**：P2 随批出图后用户判「完全不可用」，从皮肤表/设置循环/NVS 边界全链移除。
> 亮色皮肤可行性三规则与「深色图窗」策略论证保留存档（§3.4），留待 v2 重评估。

### 3.4 亮色皮肤可行性：字色两条规则 + 深色图窗策略

**规则 1a：brand/data 彩色实底块（确认按钮/顶栏波段块）上的字色 = `bg` 槽**。设计约束：每肤的 brand/data 必须与 bg 足够对比——玄金亮金块+深字、月银深古铜块+白字，**自动反转零特判**。前提限定（互审 P1-2 采纳）：**状态黄/橙块永不作文字底**（§4.0 原则 4），顶栏 0 号波段块/电池块现状 COL_YELLOW 底黑字（RadioUI.cpp:1654,1759）统一改走 brand/data 槽位。

**规则 1b：选中行（`brandDim` 底）上的字色 = `fg` 槽**。设计约束：每肤 brandDim 与 fg 足够对比——玄金暗金底+白字、月银**浅金奶油底+深字**（月银 brandDim 是浅色，正是互审抓到的规则一反例，拆 1b 后闭环：brandDim 在暗肤=暗选中底、在亮肤=浅选中底，fg 随肤反转）。brandDim 同时用作边框/轨道色，两肤下均成立。

**规则 2：品牌/数据色每皮肤独立设计，不做算法反转**。月银 brand=古铜金 `0xB07800`（饱和金白底不可读）、data=深青 `0x0088A8`，是重新设计的加深版——月银 13 槽全表+对比度抽样是 P2 第一交付物（§5 P2.1）。

**规则 3（深色图窗）**：**发光数字与波形显示元素恒定深底，任何皮肤不变**——频率数码窗（seg7/dseg/tbold 大字区）、瀑布图、场强曲线、山脊频谱、RSSI/SNR 电平条、BW/ST 数码信息行（v1.3 补入，与 LED 条同视觉语言，`RadioUI.cpp:938-980`）。实体 HiFi 同构（银白机壳+黑底 VFD 频率窗）。落地形态：
- **已有容器**（LED 行/信息块行/播放页 canvas/信号页层）：统一边框口径=恒定 `WIN_EDGE 0x2A2F34`（=现状 LED 边框灰，暗肤视觉不变；月银下深灰勾勒图窗轮廓）+恒定图窗底 `WIN_BG 0x0A0C0E`（=现状 LED 行底）；
- **需新建容器**（经典页/简约页频率窗，现状无底无边直画页底，`RadioUI.cpp:1780-1804,1901-1905`）：一次性结构变更，**P1 出图定稿几何**（避开 RDS 条/notReady/刻度尺），P2 换肤直接受益；
- 图窗内容绘制（科学色标/山脊渐变/数码白字）不改，瀑布与图窗底跨皮肤恒定、山脊按皮肤表。

**BootAnim 恒定暗底**；**预渲染位图资产 v1 全部声明恒定**（互审定调：4 套重制 wheel_disc 单版 163KB+菜单图 41KB+天气图 ~250KB 超 1.6MB 逼近 1.75MB 余量且破坏断言稳定性）——轮盘金环/齿轮、Fluent3D 菜单图标、天气图标、立体声位图按「实体硬件元素」语义恒定（实体机的金色拨轮不随壁纸变），多皮肤重制留 v2 评估。

---

## 4. 视觉体系定义

### 4.0 设计语言四原则

1. **一黑到底**（暗肤家族）/ **一白到底**（亮肤）：层次靠面板灰阶三级，不靠彩色分区；
2. **品牌色克制**：只给"人与系统的对话"（选中/标题/确认），每屏 ≤3 处视觉焦点；
3. **数据色专职**：只给"设备与世界的连接"（频率/频谱/网络）；
4. **状态色只做灯**：红黄绿只表状态永不装饰，且**状态色块永不作文字底**（§3.4 规则 1a 限定）。

### 4.1 令牌 = 语义槽位，皮肤 = 槽位取值

新建 `lib/UiTheme/`（UiTheme.h/.cpp + library.json），全仓唯一色源。结构（v1.3 定稿，无新增槽——1a/1b 规则已闭环字色）：

```c
typedef struct {
    const char *name;                      /* 皮肤名（设置页显示） */
    uint32_t bg, panel, panelHi;           /* 底色 / 面板行底 / 弹窗浮层底 */
    uint32_t fg, fg2, dim;                 /* 主文字 / 次文字 / 弱文字 */
    uint32_t brand, brandDim, brandMute;   /* 品牌强调 / 选中底·边框·轨 / 哑色文字 */
    uint32_t data, dataHi, dataDim;        /* 数据主色 / 高亮刻度 / 网格次级 */
    const uint16_t ridge[6];               /* 山脊渐变（RGB565×6，随皮肤） */
} UiSkin;                                  /* ≈64B/套（互审实测口径），4 套 ≤480B flash */
/* 恒定层（不入皮肤表）：UI_RED/UI_WARN/UI_OK、WIN_BG/WIN_EDGE、指针橙、科学色标 */
```

**访问器纪律（互审 P2-8 采纳，可行性关键）**：当前皮肤 id 必须缓存为静态变量（init/换肤点更新），访问器仅做「表内取槽 + `lv_color_hex`」；**严禁照抄 `disp_*` 先例每次读 NVS**（Brightness.cpp:187-195 每调 getUChar）——颜色访问器在绘制路径上高频调用。`lv_color_hex/mix` 为非 inline 函数但单次成本可忽略，无需缓存 lv_color_t。

#### 4.1.1 全量「旧值 → 归宿」对照表（互审 P0-2 采纳，P0 第一交付物）

**A. 入皮肤槽（玄金初值即替换值，跨主题归一在 P0b）**

| 旧值 | 现用途（文件:行） | 归宿槽 |
|---|---|---|
| `0x000000`/`0x101018`/`0x0D0F16` | 三种屏底（RadioUI.cpp:1632 等） | `bg` |
| `COL_PANEL 0x202830` / `COL_ROW 0x1A1A26` / 日历非本月 `0x303840` | 面板/行底（NetRadioUI.cpp:52 等/SettingsUI/WeatherUI.cpp:273） | `panel` |
| `0x30343A`/`0x2A2F34`/`0x2A2A38` | Toast 底/弹窗底/滚动轨（RadioUI.cpp:1958/SettingsUI） | `panelHi`（Toast/浮层）；**滚动轨同 `panelHi`** |
| `0xFFB300`×4 / `COL_AMBER_HI` | 琥珀强调（MainMenu:40 等） | `brand` |
| `0x7A5A16` / `COL_YELLOW_DIM 0x6E5A16` | 暗金选中底/电池空电/轮盘侧卡名（SettingsUI:52/RadioUI.cpp:1750/RadioUiWheel.cpp:216） | `brandDim`（两值归并，差≈1 档） |
| `0xC0A040` | 未就绪哑金（RadioUI.cpp:1876） | `brandMute` |
| `0x00D8F0` / WiFi 暗青 `0x105058` | 主青/未连接态（RadioUI.cpp:1442） | `data` / `dataDim` |
| `0xC8EFEF` / `0x0A6070` | 淡青白/暗青 | `dataHi` / `dataDim` |
| `0xFFFFFF`（琥珀系 FG）/ `0xD0D0D0`（青系 FG）/ `PCOL_GRAY 0x9A9A9A` | 主文字 | `fg` / `fg2` / `dim` |
| `0x8888A0` / `0x607078` | 弱文字两值 | `dim`（P0b 归一 0x8888A0） |
| 预置台黄点 `0xF0E040` | 刻度尺资产组 | `data` 衍生（随刻度组定） |
| 弧轨/滚动轨 `0x101418` | WeatherUI.cpp:722、NetRadioUI.cpp:1443 | `panelHi` |
| 播放页顶缓冲条 `0x2E353B`/`0x8A9298` | NetRadioPlayUI.cpp:261-262 | `panelHi` / `dim` |
| 白面板边 `0xCCCCCC`、白面板轨 `0xDDDDDD` | RadioUiMenu.cpp:730,769、NetRadioUI.cpp:1533-1582 | **P1 白面板退役后删除**（面板边=brandDim、轨=panelHi） |

**B. 入恒定层白名单（按具名符号登记，机检按符号豁免）**

| 符号/资产 | 内容 | 登记地 |
|---|---|---|
| `UI_RED 0xE05A5A`/`UI_WARN 0xE8C820`/`UI_OK 0x00C860` | 状态灯三色（5 红 4 绿 5 黄归一，P0b） | UiTheme.h 恒定区 |
| `UI_ORANGE 0xE86020` | 指针/重连 | 同上 |
| `WIN_BG 0x0A0C0E` / `WIN_EDGE 0x2A2F34` | 图窗底/图窗边（新设恒定） | 同上 |
| `COL_SEG 0xFFFFFF` + LED 槽（`LED_OFF_COL 0x3A3F45`/SNR 黄/RSSI 绿）+ `COL_INFO_TAG 0x14171B`+`COL_INFO_BG→WIN_EDGE` | 数码管白字/电平条灯槽/BW·ST 信息行（图窗内容） | UiTheme.h 图窗区 |
| 刻度尺资产组 | 蓝带 `0x0080C0@OPA_30`（v2.17b）、青刻度线、橙指针、黄点（RadioUI.cpp:293-415 canvas） | UiTheme.h 图窗区（整体恒定） |
| `WF_SEG_HEX[8]` | 瀑布热力 8 段（RadioUiTools.cpp:101-110） | 原地登记 |
| `kPalette[12]` | 台标哈希身份色（NetRadioPlayUI.cpp:117-119；注意 `kPalette[0]==UI_RED 同值` 是巧合，按符号豁免防误归一） | 原地登记 |
| `PASTEL[4]`+节日红/周末色/节气色 | 天气日历信息编码（WeatherUI） | 原地登记 |
| QR 黑白（WifiProvUI.cpp:183-184） | 扫码可读性语义，**显式登记恒定**（防被"顺手"皮肤化） | UiTheme.h 恒定区 |
| 生成物整文件 | `wheel_disc.c`/`wheel_gear.c`/`stereo_icon.c`/weather icons 32 个/`menu_icons_f3d.h` 6 个（v1 全部恒定，§3.4） | 机检文件级豁免 |

**C. 删除**：`COL_VALBG`、`TCOL_SELBG`（孤儿宏×2）、NetRadioUI 菜单复制段（P1 抽公共函数时消亡）、`0x8888a0` 小写拼写（AppUI 接访问器）。

#### 4.1.2 四皮肤全槽初值矩阵（sim 校准定稿，互审 P1-7/P1-9 采纳）

| 槽位 | 玄金(0) | 沧青(1) | 鎏金(2) | 月银(3) |
|---|---|---|---|---|
| bg | `0x101018` | `0x060A0E` | `0x120E08` | `0xE8EAEE` |
| panel | `0x1A1E26` | `0x0E1620` | `0x1E1810` | `0xF6F7F9` |
| panelHi | `0x2A2F34` | `0x18242E` | `0x2E2618` | `0xFFFFFF` |
| fg | `0xFFFFFF` | `0xFFFFFF` | `0xFFFFFF` | `0x1A1E26` |
| fg2 | `0xD0D6DC` | `0xD0DCE2` | `0xE0D8C8` | `0x3A4250` |
| dim | `0x8888A0` | `0x7A98A8` | `0x988868` | `0x707890` |
| brand | `0xFFB300` | `0x00E0FF` | `0xFFB300` | `0xB07800` |
| brandDim | `0x7A5A16` | `0x0A6070` | `0x6E5A16` | `0xE8D8A0`（浅金选中底，配 fg 深字=规则 1b） |
| brandMute | `0xC0A040` | `0x107080` | `0xC0A040` | `0x907030` |
| data | `0x00D8F0` | `0x00D8F0` | `0xE8C820` | `0x0088A8` |
| dataHi | `0xC8EFEF` | `0xC8EFEF` | `0xF0E8C0` | `0x00607C` |
| dataDim | `0x0A6070` | `0x0A5060` | `0x5A4810` | `0x5A8A9C`（互审后修：浅青亮底不可读→中深青） |
| ridge[6] | 青阶（现值 CFF6FF→2A5068） | 同玄金 | 金阶（F0E8C8→4A3A10） | 同玄金（图窗内不受亮底影响） |

### 4.2 组件规范（恒定层，四皮肤同构）

| 场景 | 现状 | 统一后 |
|---|---|---|
| 菜单/列表选中行 | 蓝底白字/双蓝/暗金 | **`brandDim` 底 + `fg` 字**（规则 1b；蓝系 3 处定义退役） |
| 非焦点列表选中行 | NetRadio 暗蓝 `0x083264` | `panel` 底 + `dim` 字 |
| RadioUI/NetRadioUI 菜单面板 | 白底灰边 | **`panel` 底 + 1px `brandDim` 边 + radius 6**（D3） |
| 调整弹窗 | 白底青边黑字 | `panel` 底 + `brandDim` 边 + `brand` 色数值 |
| Toast | 两种+缺失 | **`panelHi` 底 + `fg` 字 + radius 6**（NetRadio 补齐；D5） |
| 滚动条 | 两套 | `panelHi` 轨 + `brandDim` thumb |
| 页标题 | 混用 | **cn24 + `brand` + 左对齐 + 底 1px `brandDim` 分隔线**（WeatherUI 信息密集页豁免） |
| 确认/取消按钮 | 仅 Settings | 确认=`brand` 实底+**`bg` 字色**（规则 1a）；取消=`panel` 底+`brandDim` 边字 |
| 彩色实底块上文字（顶栏块等） | 黑字硬编码 | **`bg` 槽字色**（规则 1a）；状态黄/橙块永不作文字底 |

### 4.3 字体层级（恒定）

| 令牌 | 取值 | 场景 |
|---|---|---|
| `UI_FONT_TITLE` | `font_cn_22` + brand 色 | 页标题（恒定；2026-11-03 归一 24→22） |
| `UI_FONT_MENU` | `font_cn_22` | 弹窗式菜单条目（恒定） |
| `UI_FONT_BODY()` | `uiFontBody()` | 正文/页面列表（随档：标准 16 / 大字 22） |
| `UI_FONT_TAG` | `uiFontSmall()` | 标签/值列/提示（恒 16，两档不变；cn_14 已删） |
| `UI_FONT_NUM` | `font_mono_16` | 顶栏时钟（修 bug① 后三处统一） |
| `UI_FONT_NUM_S` | `font_mono_14` | 时长类小数字 |
| `UI_FONT_VALUE` | `montserrat_48` | 弹窗大数值（D4；OTA 页须 sim 复核布局不压进度条，见 §2.5 bug②） |

特色数字字体（品牌资产保留）：频率 `seg7`、天气 D 视图 `dseg`、B 视图 `tbold`、刻度尺 `scale`。大字档豁免清单不变，换肤与大字档正交。

### 4.4 几何令牌（恒定）

`UI_RADIUS_ROW 3` / `UI_RADIUS_PANEL 6` / `UI_RADIUS_CARD 10` / `UI_PAD_PAGE 8` / `UI_RES_W 320`、`UI_RES_H 170`（src/main.cpp:49-50 与 sim 引用；sim 帧缓冲尺寸字面量豁免）。**行高/步进 P0~P2 不动**（交互不变量，P3 单独批）。

### 4.5 换肤机制（v1.3 修订）

- **存储**：NVS `disp/skin`（u8，0=玄金 1=沧青 2=鎏金 3=月银，默认 0）；皮肤本体 `const UiSkin kSkins[4]`（≤480B flash）。**sim 桩同步**：新增 disp_skin 读取须同步 sim 桩（build_sim.py disp_* 走 radio_stub 桩先例），否则 sim 链接失败。
- **生效模型**：各页面 create 期经访问器取色，切页销毁重建即生效（互审实证边界干净：全仓仅 AppUI.cpp:36,54 建屏，所有对象皆 screen 子对象、覆盖层随宿主页销毁；唯一例外=设置页自身，见下条）。换肤瞬间屏过渡动画中两屏可能异色一帧（可忽略）。
- **设置页即时预览**：**不能照抄 `settingsRelayoutList`**（它只改几何不碰色，SettingsUI.cpp:123-137；且 `app_ui_go` 有同页守卫 AppUI.cpp:89-91）——须新增**当前页重着色通道**（对当前 screen 全量重设颜色；几何部分才参考 relayout 先例）。
- **入口**：设置页新增「主题」行=**index 12**（拨轮格数之后、返回之前，保住 0~11 既有步数基线），形态=**直切循环**（进入该行旋转即循环 0→1→2→3，即时预览；比二级列表改动面小）；连带清单：`LIST_MAX_ROWS 13→14`（SettingsUI.cpp:64,378 注释明示加行须扩宏）、sim 步数场景 `setloudend` 12→13 格（sim/main.cpp:1427-1431）及 `setboot`/`setdial` 等涉及「返回」行位置的基线注释同步；串口钩子不按设置行步进、无连带（互审实证）。
- **访问器纪律**：见 §4.1（缓存静态、禁读 NVS）。

---

## 5. 实施计划（v1.3 修订：P0 拆两步；每批独立可烧可回退）

### P0a：同值迁移 + 修 bug（零视觉，互审 P0-1 拆批采纳）
1. 新建 `lib/UiTheme/`：UiSkin 结构 + `kSkins[4]`（初值=各处现值同值；同名不同值拆细槽）+ 访问器（缓存静态）+ 恒定层（状态色/图窗色/科学色标登记）+ `UI_RES_W/H`；
2. 全仓 8 份色板与散落字面量替换为访问器/白名单符号，**值不变**（同名不同值处保持原值挂对应槽）；
3. **零裸色值机检上电**（`tools/check_ui_tokens.py` 新增）：宽口径扫描=6 位 `0x` 字面量 + `RGB565(`/`mkBox(` 整型色参 + `lv_color_hex/make`；扫描域=UI 模块+src+sim（**排除** QtfmSign/ConfigStore/AudioI2S/ArduinoJson/GFX/lvgl/vendor，防 CRC/签名常量假阳性）；白名单=**具名符号**（§4.1.1-B 表）+**生成物整文件**；另扫文字色禁令（`text_color(0x…)` 直接黑白）；禁止裸行号豁免；
4. 修 bug①（删 NetRadioUI.cpp:1365 覆盖行）；修 bug②（OTA 百分比 cn_40→m48 **并 sim 出图核 y=44+57 vs 进度条 y=100 布局**）；
5. 删孤儿宏×2（COL_VALBG/TCOL_SELBG）、AppUI 小写 hex 随迁移消亡；
6. 验收：native 全绿 + sim 全场景出图与改前**像素级一致**（唯一例外=bug①时钟字形、bug② OTA 数字形）+ 机检零命中。

### P0b：跨主题归一（视觉变化=底色/面板/弱字/状态色四处，sim 逐场景人工核对）
1. 按 §4.1.1-A 表执行归一：三底色→bg `0x101018`、panel/panelHi/dim 归一、5 红 4 绿 5 黄→状态三色、`0x6E5A16/0x7A5A16`→brandDim；
2. **轮盘层底色同步**：RadioUiWheel.cpp:525 → `uiColBG()`；**`tools/check_wheel_arc.py` 颜色点断言同步**（:228,:257-265 纯黑口径→默认皮肤 bg 值；Python 断言不能调 C 访问器，硬编码默认皮肤值并在脚本头注明与 UiTheme.h 的同步义务）；
3. 受牵连颜色点断言逐条更新（check_scale_flush/check_tick_align/sample_ref/measure_ref2/judge_bluish 等；verify_wake_sim 为成对 md5 比较无双侧金标，**无需重录**——v1.3 修正原表述）；
4. 验收：sim 全场景出图**人工逐页核对**（非像素一致断言）+ 归一映射表（§4.1.1-A）全量登记核对；与 P0a 合并走一版 beta。

### P1：视觉统一（每页 sim 改前/改后对比图，用户逐页点头）
1. **菜单面板白→暗底**（RadioUI/NetRadioUI 菜单+二级+调整弹窗，NetRadioUI 复制段抽公共函数消亡）；
2. 选中态统一 `brandDim` 底+`fg` 字（NetRadio 双蓝退役）；顶栏 0 号波段块/电池块改走 brand/data 槽（规则 1a 限定落地）；
3. Toast/滚动条/弹窗/页标题四件套 + 圆角/边距归一；
4. **图窗容器落地**：已有容器（LED 行/信息块/播放页 canvas/信号页层）统一 `WIN_BG`/`WIN_EDGE` 口径；**频率窗新建容器几何出图定稿**（经典页/简约页，避开 RDS 条/notReady/刻度尺——先出图给用户定，再落批）；
5. 顶栏抽 `uiThemeTopbar()` 共享构建（双份合并，几何不变；**顺带把「视觉不变」限定为几何不变**——0 号块色随 2 换槽）。

### P2：换肤批次（依赖 P0 机检 + P1 组件统一）
1. `kSkins[4]` 全槽激活（§4.1.2 初值）+ 山脊 ridge 按皮肤参数化（~10 行）；
2. 设置页「主题」入口（index 12 直切循环）+ 当前页重着色通道 + sim 桩 disp_skin 同步 + §4.5 连带清单执行；
3. **月银对比度抽样核**（第一交付物）：选中行 fg on brandDim、Toast fg on panelHi、按钮 bg on brand、滚动条 thumb 可见性、顶栏块深字/白字——出图不过即调 §4.1.2 初值；
4. sim：四皮肤 × 代表场景（主菜单/收音机/网收列表/播放页/设置/信号工具）出图选号定稿；全场景断言仍只按默认皮肤（玄金）跑，另加换肤动作+重着色探针；图窗断言口径=「图窗底/瀑布恒定 + 山脊按皮肤表」；
5. 预渲染位图按 §3.4 定调恒定执行（零改动），多皮肤重制留 v2 评估。

### P3：增强项（可选，逐项单独审）

LVGL theme 基建｜列表行高/步进统一（交互参数批）｜WeatherUI/WifiProvUI/AppUI 占位页接骨架｜菜单图标风格统一候选｜位图资产多皮肤重制 v2（须先重估 flash 余量与断言稳定性）。

---

## 6. 决策点记录

| # | 问题 | 结论 |
|---|---|---|
| D1 | 统一方向 | ✅ 拍板（2026-10-10）：换肤体系，全青/全金/双色/亮色均皮肤支持 |
| 新 | 亮色皮肤 | ⛔ **判死（2026-10-10 用户验收「完全不可用」）**：月银随 P2 出图后撤销，v1 三套暗底；三规则/图窗论证存档留 v2 |
| D2 | 全局底色 | 随皮肤走（四肤各自定，见 §4.1.2） |
| D3 | 菜单白面板 | 按建议执行：改暗底（色随皮肤） |
| D4 | 弹窗大数值 | 按建议执行：m48（OTA 布局须复核） |
| D5 | Toast | 按建议执行：panelHi 底浮层 |
| 新 | 皮肤集 | v1 三套：玄金/沧青/鎏金（月银判死移除），色值 P2 出图定稿 |
| 新 | 互审 | ✅ ds4pro 备用链 PASS-WITH-NITS（2P0+9P1+8P2，2026-10-10）**全数采纳**：P0 拆 a/b、映射表补全、字色规则 1a/1b、图窗边框 WIN_EDGE 恒定、位图 v1 恒定、入口 index12 直切、山脊随肤/瀑布恒定、kSkins[4]、访问器禁读 NVS |
| 新 | 频率窗几何 | P1 出图后用户定稿（需新建容器，§3.4 规则三） |

---

## 7. 风险与回归清单

1. **字库红线**：统一文案不新增汉字；若必须加，重跑 `gen_fonts.sh` + `check_font_chars.py` 机检，固件+sim 全重建再出图；
2. **轮盘层短路优化**：层底色走 `uiColBG()` 后仍是纯色、COVER 短路不破坏；`check_wheel_arc.py` 颜色点在 P0b 同步（Python 侧硬编码默认肤值+脚本头注明同步义务）；
3. **步进/位序不变量**：P0~P2 不动行高步进；「主题」行插 index 12 保住 0~11 基线；`setloudend` 12→13 格等 sim 步数基线同步；受色值牵连的颜色点断言**逐条更新**（verify_wake_sim 成对比较无需重录）；
4. **白面板→暗面板**波及 PIL 采样点/暗色阈值，逐场景重校；
5. **并行会话**：P0 全仓机械替换须独占窗口期；`git add` 前逐文件 diff 核对（b84340f 教训）；每验收节点 commit；
6. **性能**：纯色填充与色值无关；访问器=表取槽+lv_color_hex（禁读 NVS）；换肤重建=切页同级；图窗边框是既有 border 属性零新绘制成本；
7. **换肤破绽**：机检（宽口径+符号白名单+文字色禁令）是硬门；漏网硬编码色/白字假设在换肤后直接穿帮（月银最致命）；QR 黑白等恒定语义显式登记防"顺手"皮肤化；
8. **月银专项**：13 槽对比度逐场景核（P2.3 交付）；图窗轮廓在亮底可见须出图确认；真机 LCD 白底均匀性/最大亮度观感须真机验收（sim 判不了背光）；
9. **位图资产**：v1 全部恒定（flash 余量保护：4 套重制>1.6MB 逼近 1.75MB 余量）；多皮肤重制留 v2 并先重估；
10. **发版**：P0(a+b) / P1 / P2 各一版 beta；真机回归点=主菜单→收音机菜单/弹窗→网收列表/菜单→设置全页（含换肤+切页生效+重启保持）→信号工具→轮盘→四皮肤抽查（月银重点：白底可读性/图窗轮廓/背光观感）。

## 8. 实施记录

### P1（2026-10-10 实施完成 b663266+18344f9，对比图交用户逐页点头中）
- **菜单面板白→暗底**：RadioUI/NetRadioUI 菜单+二级面板=panel 底+brandDim 1px 边；未选字 dim/选中行 brandDim 底+fg 字；NetRadio 双蓝退役（非焦点选中=panel 底+dim 字）；白面板/蓝选中退役区宏使用点全仓清零（宏定义待 P2 删）；
- **调整弹窗统一**：panel 底+brandDim 1px 边+数值品牌金+进度填充金（RadioUI/NetRadioUI 共 3 处）；
- **滚动条统一**：轨 panelHi+thumb brandDim；
- **radius 三档**：Settings 行 8→ROW 3、五弹窗 8→PANEL 6、MainMenu 卡 12→CARD 10；
- **顶栏合并 P1-5**：lib/UiTheme/UiTopbar 收拢双份右四件构建（几何=收音机页校准值零变化；网收 WiFi 角标统一为收音机芯片形态）；两页各删 ~90 行改句柄赋值（clockLbl 等=lv_obj_get_child(clockBlk,0)，child 序=图标0/角标1 两页一致）；
- **页标题分隔线撤回**：Settings LIST_Y0=38/WifiProv QR_Y=28 满排无落点（出图核实压内容），P3 版面重排再评估；NetRadio 无 toast 挂点=伪需求不补；
- **频率窗候选 A**（tools/p1_freqwin_candidateA.png）：x4..236 y30..118 WIN_BG+WIN_EDGE r6 示意已出图——**用户同意方案（2026-10-10）=维持现状不实施**（三套暗底下视觉收益小，方案原则=已验收资产不动；简约页整页天然图窗不受影响；候选几何留档，v2 亮肤重启时作为地基）；
- **对比图**：tools/p1_review_*.png 九页（menu/lightset/volc/netlist/netplay_menu/netvol/netcat/settings/promomenu），改前=worktree c65cd49 渲染；
- 教训：①批量替换脚本中断=半套替换态（NetRadioUI 14 处漏项：面板底误挂 fg 呈白底残留），**pair 断言失败必须全量重跑该文件全部 pair，不可只补失败项**；②worktree+junction .pio 出「改前」参照图比 stash 安全。
- 门禁：pio SUCCESS/native 241 绿/机检零裸色值/轮盘断言 ALL PASS；像素守护 51 场景 DIFF=P1 视觉变化本体（以对比图人工核对替代）。

### P2（2026-10-10 实施 7887723 + 月银判死回退 c40e046）
- NVS `disp/skin`（Brightness uifont 样板）+main 启动恢复（绘制路径零 NVS）+radio_stub 桩；
- 设置页「配色」index12 直切循环+`settings_reskin()` 当前页重着色；LIST_MAX_ROWS 13→14；sim setloudend 步数 12→13；「皮/肤/题」3 字不在字库（贴线禁加字红线）→等义文案「配色/黑金/全青/全金」；
- 规则 1a 全量落地：彩块字色 UI_PANEL_TEXT→`uiHexBg()` 共 19 处；P1 退役区 6 宏连定义带白名单删除；
- sim `skinN` 前缀钩子（**建页前剥离**——inject 在 app_ui_init 后的时序坑实证）；
- **月银判死回退**：用户验收「完全不可用」→kSkins[3]/循环 %3/NVS 边界>2/钩子 0..2/§3.3/§6 全链收敛三套暗底；月银 dataDim 浅青不可读教训（亮肤槽值须反向加深）存档；
- 门禁：pio SUCCESS/native 241 绿/机检零裸色值/轮盘 ALL PASS/字库 978 字。
- **发版（2026-10-10，用户同意方案后）**：v2.23.35 beta 通道 **id=38**（ota_publish 4 行 notes；平台字库机检拦「鎏」→notes 换「全金」——OTA notes 与设备文案同受设备字库约束，新坑入档）；公网 manifest 验证一致；频率窗=维持现状（用户同意方案，候选几何留档 v2）；git tag v2.23.35。

### P0a（2026-10-10 完成 c115492）
- **lib/UiTheme** 落地：UiSkin 四肤表（kSkins[0] 玄金=现值快照；[1..3]=§4.1.2 草稿）+ 12 槽 `uiHexXxx()` 访问器（uint32 形态兼容三目表达式）+ 恒定层（状态灯/图窗/刻度/日历资产/QR 黑白/UI_SEG_GHOST）+ P0b 暂存区 16 宏 + P1 退役区 6 宏 + UI_RES_W/H；
- **迁移**：13 文件 ~330 处（token 180+func 146+行级特例），8 份色板删除；BootAnim/sim 审核器/生成物按 §3.4 恒定豁免；山脊渐变→`uiSkinRidge()` 随肤参数化；
- **机检上电**：`tools/check_ui_tokens.py`（6 位 hex 宽口径+注释剥离+科学色标数组体豁免+真源目录豁免）PASS 零裸色值；
- **修 bug**：①网收顶栏时钟删覆盖行恢复 mono16 定宽；②OTA 百分比 cn_40→montserrat_48（y44→40 防压进度条，sim 实测差异区 x112-208 y49-82 即数字区）+ 删 cn_40 DECLARE；
- **像素守护**：`tools/p0a_pixel_guard.py` 58 场景基线对比——51 SAME + 7 DIFF 全部归因 bug①（6 网收顶栏页时钟块 x128-187 y7-18）与 bug②（OTA 数字区），零意外像素变化；
- **门禁**：pio SUCCESS / native 241 绿 / 字库机检 978 字 OK。
- 教训：迁移脚本 func 映射曾漏执行（token 先行致中间损坏态），补跑幂等脚本修复——**映射表驱动替换必须 func/token 同批执行**。

---

## 9. 参考来源

- [LVGL Styles & Themes 官方文档](https://lvgl.io/docs/open/overview/style)
- [Shanling Q1 复古 HiFi 播放器](https://www.head-fi.org) / [Eddict Player](https://play.google.com/store/apps/details?id=com.shanling.eddictplayer)（黑金+暖色数据业界同构）
- [Dribbble 暗色音乐播放器 UI 集](https://dribbble.com)
- [ESPHome LVGL 主题实践](https://lvgl.espboards.dev)
- 互审报告（opt-review-ds4pro，2026-10-10，本仓会话内归档）
