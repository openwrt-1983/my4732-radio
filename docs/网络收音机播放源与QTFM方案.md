# 网络收音机播放源与 QTFM 内置源方案 v2.1

> 状态：**互审通过（v1 FAIL→v2 复审 PASS-WITH-NITS，余项已吸收）→ PC 模拟已实施**
> （2026-10-02：native 144/144 全绿【含新增 test_qtfm_sign 15 例】；固件编译过；sim 四场景
> 出图 netmenu/netsrc/netqtfm/netcat 待用户看图点头，**未烧录**）。
> 互审记录见附录 A；实测留痕见附录 B。UI 与代码标识一律用 **QTFM**（规避品牌/版权字样）。

## 实现状态（2026-10-02）

> **v2.3 类型分类版（用户定案 2026-10-02：省分类"感觉不太好"，要音乐/新闻这类类型分类）**：
> 蜻蜓官方 classes 字段实测验证（webbff `radioPage(cid:432){classes}` 返回 13 类，类 id 同走
> `radioPage(cid:{类id}){contents}` 分页抓取）——**QTFM 分类轴从省切换为官方类型分类**：
> 资讯181/音乐175/交通221/经济34/文艺32/都市36/体育3/双语1/综合288/生活34/旅游13/曲艺5/方言11
> = **13 类 1034 台全部当日实测存活 200**（每台同 cid 跨类共享实测结果；类内按官方序）。
> 原 v2.2 省分类（32 省 291 台）废弃。
>
> **v2.2 省分类（已被 v2.3 取代，留档）**：
> QTFM 源改为**多虚拟分类段**——`QTFM_CATS` 分类表（央广+31 省，按目录省序）+ 分组台表
> `QTFM_STATIONS`（**291 台全部当日实测存活 200**，字库门禁 722 字全绿）；虚拟分类段
> `NRC_QTFM_CAT..+31`（int16 域；catIdx/stationIdx 已加宽 int16，NVS stn0 改 u16，
> 旧 u8 值回落首台可接受）；**切 QTFM 源直接落分类列表**（省结构即见），确认省进台列表；
> 分类属设备端固件常量，不占 8 类位、不受单类 128 台限制。native 15/15+固件编译过+
> sim netqtfm（分类列表）/netqtfmst（北京台列表 1/10）双场景验证。

- lib/QtfmSign（QtfmSign.h/.cpp + 内置 MD5 + library.json）：三端同源纯逻辑；golden 向量
  实测中抓出并修复 https 路径提取 bug（`://` 第二斜杠误命中）与降级判定未用注入时间 bug
- lib/NetRadio/NetSrc.h：头内实现视图过滤（三端单文件）；NRC_QTFM_CAT=120 起段
- lib/NetRadio/QtfmStations.h + tools/gen_qtfm_stations.py + tools/qtfm_curated.json：
  **v2.3：1034 台/13 类型分类**（classes 轴；同 cid 跨类共享实测；制备/生成两端字符集
  均含空格 0x20——漏空格曾误丢 33 台名；字库门禁 939 字全绿，--fix 累计并入 29+31 字
  【均一级在库零字形变化】）。v2.2 历史值：291 台/32 省（prov 分组、央广置顶；门禁
  check_font_chars --fix 累计并入 29 字【均 GB2312 一级已在库，字形集零变化未重建字体】）
- NetRadio.cpp：§3.3 触点 12 条全落（cat_name/count/station_name 虚拟段查表、进页 cur_cat
  反查）；NCMD_SET_SRC + NVS "src" + 快照 src 字段；qtfm NVS 域密钥注入；doPlay 签名钩子+
  时间降级（未对时→裸链+非阻塞 configTzTime 触发，零阻塞等待）
- RbSync：rb_sync_cat_id/rb_sync_forget/rb_sync_forget_all（本地实例 NVS，多任务安全）；
  WifiProv 三处挂接（删类/reseed/文本导入）
- NetRadioUI：MI_SRC 菜单项（LV_SYMBOL_LIST）；s_subKind 二级参数化；左栏 4 行滚窗+
  视图重建+空视图提示行（"未同步"/"无分类"，文案较方案缩短适配 70px 行宽）；进页
  cur_cat 反查（互审 R1）；源名短名化（本地/订阅/QTFM，用户定名）
- sim：radio_stub 播放源/QTFM 虚拟分类段正式实现（真台表数据）；netsrc/netqtfm/netqtfmst
  场景（真实交互链）；raw2png.py 转图
- 遗留待真机：签名直链真机播放/断流看门狗表现/NTP 触发链——随下批烧录验收

## 0. 背景与实测事实（2026-10-02，本机+互审代理双重复测）

蜻蜓FM 直播流签名算法公开且复刻验证通过；**同时实测裸链（不带签名）也返回 200**：

- 直链模板：`http://lhttp.qingting.fm/live/{频道ID}/64k.mp3`，可选签名参数 `?app_id=web&ts={hex(unix秒+3600)}&sign={HMAC-MD5}`
- 签名串：`app_id=web&path={百分号编码的 /live/{ID}/64k.mp3}&ts={同 ts}`，密钥 `Lwrpu$K5oP`；**path 必须百分号编码**，错签/错 key/未编码 path=403
- **CDN 只校验"签名的对错"，不强制要求签名**（同日 10+ 频道裸链 200，含设备类 UA）。因此签名定位为**防御层**：当前裸链即可播；若 CDN 日后恢复强制签名，设备端因每次播放现场签名而**无需发版自愈**
- 仅 64kbps MP3 存在；CDN 推流快于实时（8 秒收 131KB）；鉴权只在建连时检查，长播不重验
- 双域名同算法：`lhttp.qingting.fm` / `lhttp.qtfm.cn`（另有 `-hw` 后缀变体主机，§3.4 一并识别）
- 央广老 ID（中国之声 386）死；新 ID 15318317 活（编号无规律）；**入库标准 = 频道存活实测 200（签名/裸链任一）**
- 目录 API 活着：POST `https://webbff.qtfm.cn/www`（GraphQL 无鉴权，31 省）；8DE4732A/fm data.json（500+ 台）可当精选池
- **附带收益**：出厂种子表（NetConfigData.h）现存 16 条蜻蜓裸链（当年可用、近期部分 404）——doPlay 统一签名钩子将使其**静默复活**

## 1. 现状盘点（三源映射）

设备现有一个**统一网收目录**（ConfigStore `/cfg/net/`，≤8 分类 × ≤128 台 × 单类 ≤32KB），全部播放走 `netradio_cmd_play(cat, idx)` → 任务层现读 URL → `connecttohost`。三个"源"实为这个目录上的**三种来源**：

| 用户语境 | 现状 | 存储 |
|---|---|---|
| 本地配置（门户配置） | 门户增删改的分类 + 出厂种子（NetConfigData.h 2 类 107 行，`configNetReseed` 恢复） | ConfigStore 分类 |
| 订阅源（NAS 配置） | RbSync：NAS nginx `/netdir/`（与 OTA 同源），netSvc 会话顺带同步，同 catId 覆盖导入，类位记 NVS `rbsync/cat0..3`（≤4） | ConfigStore 分类（在线类） |
| QTFM | **不存在，本方案新增** | 固件常量表（§3） |

## 2. 目标与非目标

**目标**
1. 网收 L1 菜单加「播放源」项 → 二级菜单三选一：本地配置 / 订阅源 / QTFM，当前源行首 `*` 星标（沿用二级菜单现值星标惯例，**不用 ✓**——U+2713 不在字库）并记忆（NVS）。
2. 选源后分类列表按源过滤；QTFM 直接落入其台列表。
3. QTFM 固件内置精选台（60~100 台），播放时设备端现场签名，用户无感、零维护。
4. 签名密钥内置默认 + NVS 应急覆盖位（API/串口可写，门户表单后续可选）。
5. 不烧录交付：native 单测 + PC 模拟器出图。

**非目标**
- 蜻蜓目录设备端在线同步（ID 迁移年级事件，更新走固件发版）。
- HLS（央广官方 m3u8，另战役）。
- ConfigStore schema / 门户 API / 门户表单变更（qtfmKey 走独立 NVS 域，见 §5；门户 115 用例零影响）。
- **修复存量"NVS 按 id 恢复上次台"缺口**：门户方案 §4 承诺的按 id 定位恢复从未落地（现状=位置记忆），属存量缺口不并入本战役，仅要求本战役新路径不依赖它（§5）。

## 3. 总体设计：源 = 视图过滤 + QTFM 虚拟内置类

### 3.1 QTFM 走「虚拟类」而非真分类

- **方案甲（采纳）虚拟类**：QTFM 台表为固件常量（`QtfmStations.h`），不进 ConfigStore；NetRadio 访问器层在源过滤视图内追加虚拟分类。门户不可见、不可误删、**不占 8 类位**。
- **方案乙（否决）真分类**：占 1 类位后 8 类位 = 种子 2 + 订阅 ≤4 + QTFM 1 = 7，用户自建仅剩 1；且门户可见可删（删了开机复活，行为怪）。
- **产品取舍留档（互审 P2-5）**：QTFM 类不可编辑/排序/删除；"想改表"的唯一答案 = 发版。QTFM 表与本地种子**不联动不互斥**（互审 P2-4：同名台可能双份，如怀集音乐之声，属预期行为非 bug）。

类位预算（互审已复核成立）：8 = 种子 2 + 订阅 ≤4 + 用户自建 ≥2。

### 3.2 索引模型与视图 API（lib/NetRadio，纯逻辑抽 NetSrc.h 可 native 测）

**索引模型**：真实分类 idx = `0..s_rcN-1`；QTFM 虚拟类固定 `NRC_QTFM_CAT = 120`（真实 idx ≤7 恒不冲突；int8/u8/NVS cat 键全兼容）。任务侧统一辅助判定（互审 P0-1 修法核心）：

```c
static bool rcCatIsQtfm(int cat);            /* cat == NRC_QTFM_CAT */
static bool rcCatOk(int cat);                /* (0<=cat<s_rcN) || rcCatIsQtfm(cat) */
static int  rcCount(int cat);                /* 真实类查缓存；虚拟类查 QTFM 表 */
static bool rcCurUrl(int cat, int idx, char *out, size_t cap); /* 虚拟类取表模板 */
```

**视图 API**（UI 唯一入口，过滤在 NetRadio 层做——互审 P1-1 修法）：

```c
uint8_t netradio_get_src(void);              /* 当前源（NVS 记忆） */
void    netradio_cmd_set_src(uint8_t src);   /* 切源命令（队列投递，任务侧写 NVS "src"） */
int     netradio_src_cat_count(uint8_t src); /* 视图内分类数 */
int     netradio_src_cat_at(uint8_t src, int viewIdx); /* 视图idx→真实cat idx 或 NRC_QTFM_CAT */
const char *netradio_src_name(uint8_t src);  /* "本地配置"/"订阅源"/"QTFM" */
```

- 视图归属：LOCAL = 全部真实类 − 订阅类；SUB = 订阅类；QTFM = 仅虚拟类。
- 订阅类集合来自 RbSync 新访问器 `int rb_sync_cat_id(int slot)`（NVS 只读；悬挂 id 处置见 §9 风险表与 §10-5）。
- **语义明确**：`netradio_cat_count()` 维持"真实类数"不变；QTFM 虚拟类**只在 QTFM 视图出现**（不无条件 +1，消除 v1 §3.3 与 §3.2 的矛盾）。

### 3.3 任务侧守卫触点全表（互审 P0-1：v1 缺口补齐；实施逐条过）

| # | 触点（NetRadio.cpp） | 现状行为 | v2 改动 |
|---|---|---|---|
| 1 | 播放请求槽校验（`reqCat < s_rcN` 处） | 虚拟 idx 被拒 | 改 `rcCatOk(reqCat)` |
| 2 | 请求槽台位校验（`reqIdx < rcCount(s_curCat)`） | 用旧类判定 | 放行时段落 `rcCount(reqCat)` |
| 3 | doPlay 入口双守卫（`s_curCat >= s_rcN` return） | 虚拟类被静默拒 | 改 `!rcCatOk(s_curCat)` |
| 4 | 目录版本变化重置（`s_curCat >= s_rcN → 0`） | 播放中目录一变跳类 0 | 真实类消失才重置；`rcCatIsQtfm` 保留 |
| 5 | `netradio_station_count/name(cat)` | 虚拟类 0 / 串名（名称缓存 early-return） | 虚拟类读 QTFM 常量表（只读，不进缓存） |
| 6 | `rcReloadNamesLocked` early-return | `cat >= s_rcN` 直接 return | 虚拟类跳过缓存填充（合法） |
| 7 | `rcCurUrl()` 现读 | `configGetNetStationById` | 加虚拟类分支取表 |
| 8 | **签名钩子（唯一点）** | — | doPlay 内 rcCurUrl 成功后、功放闸门前：`qtfm_sign_url()`；**谓词与门控同一**（凡后缀命中的 URL，含 16 条种子真实类台）；返回 false=snapErr 返回不连接 |
| 9 | nvsFlush cat 键（u8） | 写真实 idx | 写 120 合法（u8 域内）；恢复路径见 §5 |
| 10 | `netradio_cur_cat()` | 返回真实 idx | 可返回 120（UI/状态口径一致） |
| 11 | `netradio_cat_name(cat)` | 120 返回空串（互审 R2） | 虚拟类返回 "QTFM" |
| 12 | UI 进页初始化（`s_catIdx=cur_cat` 后 `>=cat_count 钳 0`） | 120 被钳成 0，任务播 QTFM 界面显本地类（口径断裂，互审 R1） | 进页用 `netradio_src_cat_at(当前源, i)` 反查视图内索引；反查不到落 0 |

**硬性验收**：QTFM 选中→播放请求→doPlay 全链通；进页恢复 QTFM 上次台时左侧视图与任务口径一致。

### 3.4 签名模块（新 lib/QtfmSign，无 Arduino 依赖）

```c
bool qtfm_sign_url(char *url, size_t cap);   /* 主机「等于或后缀」.qingting.fm / .qtfm.cn（覆盖裸域与
                                                lhttp / lhttp-hw 变体）且路径 /live/ 开头 → 追加签名；
                                                已带 query 一律剥除重签（目录陈旧签名 URL 免 403）；
                                                非 QTFM URL 原样返回 true；追加后超 cap → false */
void qtfm_set_key(const char *key);          /* 应急覆盖（纯内存态；NVS 胶水在 Arduino 侧调用方） */
bool qtfm_time_ok(void);                     /* time(NULL) > 2026-01-01 */
```

- 识别用**主机等于或后缀**（互审 N4：裸域 `qingting.fm` 也要命中；`-hw` 变体一并覆盖）。
- HMAC-MD5：内置公有领域 MD5 实现（~200 行）——native 单测与固件**同一份代码**，golden 向量全绿即设备正确（互审已认可单一代码源方案）。
- ts = `time(NULL)+3600` 小写 hex；签名串 path 全百分号编码；成品 URL ~108B < 161B 缓冲（互审实测复核）。
- **模块形态（互审 N2）**：QtfmSign 纯逻辑无 Arduino 依赖、无 NVS/OS 胶水（sim/native/固件三端同一 .cpp 直编）；NVS 持久化由 NetRadio（Arduino 侧）在初始化时读 `qtfm` 域后调 `qtfm_set_key` 注入。
- **单点调用**（互审 P1-7）：仅 doPlay 触点 #8；URL 已带 query 剥除重签（陈旧签名自愈）。
- 单线程约定：仅 netradioTask 上下文调用。

## 4. 时间门控（NTP）——互审 N1 修订：降级而非拒播

冷启动常态（互审指正）：netSvc 首个会话按 6h 节拍等唤醒，**开机后最长 ~6h 无对时**——门控是主路径不是边角。且互审实测：**无效 ts（1970 基准）的签名会被 CDN 403**，比裸链直连更糟。

**策略：时间不可得 → 跳过签名、按裸链连接（防御层定位的自然降级），永不因未对时拒播。**

- 门控谓词与签名钩子（触点 #8）**同一**：凡 `qtfm_sign_url` 会识别的 URL（含 16 条种子真实类台）都走"时间 ok→签名 / 不 ok→裸链"。
- 时间不可得时的**非阻塞**补救：本次会话首次遇到 QTFM URL 且 `!qtfm_time_ok()` 时顺手 `configTzTime(...)` 触发 SNTP（立即返回不等待，WiFi 归属为网收时安全性与 netSvc 借网态对时同构，main.cpp:626-630 先例）；对齐成功的后续播放自动升级为签名连接。**无任何阻塞等待**（v2 的 5s getLocalTime 等待删除，红线更稳）。
- 会话标志定义：PAGE_ENTER 命令清零（互审 N1）。
- sim 下 PC 时间恒 ok，不影响出图。

## 5. 数据与记忆

- **上次台记忆沿用现有位置制**（cat u8 + stn 位置，互审 P0-2 修法：不依赖不存在的 id 恢复机制）：QTFM 上次台 = cat=120 + 表内 idx；恢复守卫 = `rcCount(120)` 越界回退（表缩容防崩，native 用例覆盖）。id 制恢复为存量缺口（§2 非目标），本战役**不升 NVS ver**（ver>3 会 clear 全命名空间，互审警示）。
- **播放源记忆**：netradio NVS 新键 `src` u8，任务侧写；**src 入 NetRadioStatus 快照**（互审 N3：UI 乐观更新+快照确认，同音量惯例；LVGL 线程不直读任务侧 Preferences）。
- **签名密钥覆盖位**：**独立 NVS 域 `qtfm`**（键 `key`），由 NetRadio 初始化读出后 `qtfm_set_key` 注入（模块本体无 NVS 胶水，互审 N2；ConfigStore net 域无 KV 机制、manifest 定式重建会丢键、txt 无键值语法，故不动 ConfigStore）。应急写通道 = 串口调试钩子 + API；门户表单后续可选（不在本战役）。

## 6. UI 交互（lib/NetRadioUI）

- L1 菜单 6→7 项：`MI_SRC` 插在 MI_BGP 后、MI_HOME 前，图标 `LV_SYMBOL_LIST`；枚举无持久化依赖（互审 G 点核实：菜单焦点不落 NVS），滚窗机制现成。
- **二级子菜单参数化**（互审 P1-6 修法）：现有 NU_SUB 为亮度专用（行集/旋转取模/点击分支写死），新增子菜单种类标志 `s_subKind`（亮度 / 播放源），行文本集、旋转行数、点击分派按种类走；播放源 3 行：`本地配置 / 订阅源 / QTFM`，当前源行首 `*`。
- **选源确认后**：`netradio_cmd_set_src`（UI 乐观置源+快照确认）→ 左栏分类行**按视图重建**（互审 P1-1 修法）：
  - 左栏行模型改造：分类窗格改 **4 行窗口 + 滚动条**（复用右栏台列表滚窗模式）；
  - 切源重置 s_catIdx/s_stIdx/显示模式，重建行文本与显隐；
  - QTFM 视图 = **1 个分类，进入即台列表模式**（返回键回分类列表见 QTFM 单类行，名称来自触点 #11，口径一致——互审 R2 统一）。
- 订阅源空视图：提示行「未同步（设置→电台目录）」（与设置页口径统一，互审 P2-6），不可选；本地空视图提示「无分类」。
- 台名/菜单字均已在字库（订/阅/源/播/放/本/地/配/置 互审逐一验库通过）；星标用 ASCII `*`。
- **双列表焦点语义 v2（用户定 2026-10-02，替代原黄/青强边框方案）**：左栏顶部加标题条显示当前源名
  （本地/订阅/QTFM，cyan-dim 底白字）；焦点区分改为选中行底色——焦点列表选中行=亮蓝 0x1064C8、
  非焦点列表选中行=暗蓝 0x083264（二稿压暗=亮蓝半亮度），两栏边框统一 1px 暗青。左滚动条轨道对齐
  分类行区。标题条二稿：全宽通边上左右零留空直角（标准标题栏画法），label 行盒 18 上移 2px
  （cn_14 基线偏下补偿，像素量测定稿上下留白 3/3.5px）。

## 7. QTFM 内置台表生成链（tools/gen_qtfm_stations.py）

- 输入 `tools/qtfm_curated.json`（人工精选：央广 15318317 + 各省 major；来源 8DE4732A data.json + webbff + 互审复测补充的存活频道池；**入库标准 = 实测 200**）。
- 生成 `lib/NetRadio/QtfmStations.h`（name ≤48B / cid / url 模板）。
- **字库自检复用 tools/check_font_chars.py 单真源**（互审 P2-2：QtfmStations.h 在扫描目录内会被自动发现；生成器不另写字集逻辑）；超集台丢弃并报告，**丢弃后余量 <60 台报警**（备选池顶替）。
- `QTFM_VER` 仅诊断用（串口打印），**不做设备侧比对**（互审 P2-1：表随固件走，写死"不加同步逻辑"防未来误加）。
- **来源与巡检责任（互审 R5）**：台名/ID 为蜻蜓公开目录事实数据，无许可负担；金丝雀（8DE4732A/fm Actions 停更=蜻蜓改动）为**人工不定期巡检**，无自动告警——台批量失联时的排查入口即它。

## 8. 构建与模拟器同步（互审 P2-3 全清单）

- `lib/QtfmSign/QtfmSign.cpp`（真实现，纯 C）进 sim 双脚本源清单：build_sim.py proj 段 + build_sim_win.py SRC 段（**单一代码源，radio_stub 不另写透传 stub**，防重复符号）；新模块配 `lib/QtfmSign/library.json`（项目惯例）。
- sim/alarm_stub.cpp 增 `rb_sync_cat_id()` stub（现有 rb_sync_* stub 同址）。
- **radio_stub 增视图 API 假实现**（互审 R3：NetRadioUI 在 sim 编译，缺符号必链接失败）：`netradio_get_src/cmd_set_src/src_cat_count/src_cat_at/src_name` + netsrc/netcat 场景假数据（本地 2 类+订阅 1 类口径）。
- platformio.ini `[env:native]` 测试构建：QtfmSign 相对 include 或 lib_deps 显式登记（对齐 ConfigStore lib_ignore 惯例，规避 native LDF 扫描不可靠）。
- sim/main.cpp `inject()` 注册新场景：`netmenu`（L1 7 项）、`netsrc`（二级 3 项星标）、`netqtfm`（QTFM 台列表）、`netcat`（本地过滤视图）。
- native 单测 `test/test_qtfm_sign/`：RFC 2202 HMAC-MD5 标准向量；固定 ts+key golden 向量（python 预生成）；URL 识别（双域名后缀/-hw 变体/已签跳过/非 QTFM 透传/超长 false）；ts hex 格式；NetSrc 视图分组纯逻辑；QTFM 位置记忆越界回退。

## 9. 风险与对策

| 风险 | 等级 | 对策 |
|---|---|---|
| 蜻蜓轮换签名算法 | 中 | 发版；密钥轮换=NV S 域改 key 即活（§5）；8DE4732A/fm 30 分钟金丝雀预警 |
| 蜻蜓恢复强制签名 | 低 | **无需动作**：设备端每次播放现场签名（§0 防御层定位） |
| 蜻蜓 ID 迁移 | 低-中 | 单台失效不连坐；发版更新精选表 |
| RbSync 悬挂类 id / id 复用误判（互审 P1-5/R4） | 中 | 新增 `rb_sync_forget(catId)`：门户删类**与 reseed/文本导入整域重建**成功路径同步清槽（重建恒用小 id，不清则归属误判）；"删除→新建→同步"三步回归用例 |
| 冷启动未对时即播 QTFM | 低 | §4 降级策略：跳过签名走裸链（实测裸链 200），非阻塞触发 SNTP，永不拒播 |
| 订阅类占满致本地视图空 | 低 | 空视图提示行；类位预算现状健康 |
| 「QTFM」命名联想溯源 | 低 | 仅 UI/文档用 QTFM，无蜻蜓字样/logo |

## 10. 实施清单（复审通过后执行）

1. `lib/QtfmSign/`（QtfmSign.h/.cpp + 内置 MD5 + library.json）+ `lib/NetRadio/NetSrc.h`
2. `lib/NetRadio/QtfmStations.h` + `tools/gen_qtfm_stations.py` + `tools/qtfm_curated.json`（check_font_chars 自检+存活实测）
3. NetRadio.cpp：§3.3 触点 11 条逐项 + 视图 API（§3.2）+ 时间门控（§4）
4. RbSync：`rb_sync_cat_id()` + `rb_sync_forget()`（门户删类路径挂接）+ sim stub
5. NetRadioUI：MI_SRC 项 + 子菜单参数化（s_subKind）+ 左栏 4 行滚窗 + 视图重建/重置 + 星标/提示行
6. sim 同步全清单（§8）+ 四场景出图
7. `test/test_qtfm_sign/`；`pio test -e native` 全绿
8. 文档：本方案补「实现状态」；AGENTS.md 概览加一行

## 附录 A：互审记录

**v1（2026-10-02，opt-review-ds4pro，判定 FAIL）**：3P0/7P1/6P2，全部吸收——
P0-1 虚拟类守卫触点缺口（→§3.3 全表）；P0-2 NVS id 恢复机制不存在（→§5 改位置制+非目标声明）；P0-3 裸链 200 与"签名制"叙述相反（→§0 重写+防御层定位）；P1-1 过滤落点/行模型（→§3.2 视图 API+§6 左栏滚窗）；P1-2 ✓ 不在字库（→§6 改 `*`）；P1-3 时间门控常态性/退避（→§4）；P1-4 qtfmKey 落点（→§5 改独立 NVS 域）；P1-5 悬挂 id（→§9+§10-4）；P1-6 子菜单参数化（→§6）；P1-7 签名单点/后缀识别/溢出路径（→§3.4）；P2-1~6（VER 降诊断/复用 check_font_chars/sim 清单/不互斥声明/取舍留档/文案口径）均采纳。互审代理同日独立复测签名算法与频道存活，结论与 §0/附录 B 一致。

**v2 聚焦复审（2026-10-02，同代理，判定 PASS-WITH-NITS）**：3P0 全闭环。余项吸收——
N1(P1) 时间门控范围与签名面不一致+无效 ts 403 实测（→§4 改降级策略：时间不可得跳过签名走裸链，删 5s 阻塞等待）；R1 UI 进页钳 0 口径断裂（→§3.3 #12 反查映射）；R2 §6 行数矛盾+cat_name(120) 空串（→§3.3 #11+§6 统一"1 类进入即台列表"）；R3 radio_stub 视图 API 漏项（→§8）；R4 reseed/文本导入清槽（→§9）；R5 来源/巡检责任（→§7）；N2 QtfmSign 无 NVS 胶水（→§3.4/§5）；N3 src 走快照（→§5）；N4 裸域命中+陈旧签名重签（→§3.4）。

## 附录 B：实测留痕（2026-10-02）

- 签名矩阵：正确签名 200；未编码 path 403；错 key 403；签名串 ts/app_id 不一致 403；参数顺序不敏感。
- 裸链存活池（互审补充）：15318317/4804/20500149/20500150/15318569/20500182/20210755/1223/273/5022308 皆 200；386/15318191/20500181/20207762~64/20210756 签名裸链两态皆 404（死台）。
- 仅 64k.mp3 存在（128k/32k/64k.aac 404）；HTTP 明文 200；双域名同算法。
- 本机验证命令：python HMAC-MD5（key=Lwrpu$K5oP，sign 串 path 全 quote）+ urllib 实取；帧同步扫描（128KB→1094 sync）证实真 MP3 流。
