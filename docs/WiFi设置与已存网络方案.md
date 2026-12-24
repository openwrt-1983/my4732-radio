# WiFi 设置优化与「已保存的网络」方案

版本：v1.2（2026-10-11 定稿；互审 1 轮 1P0/5P1/9P2 全吸收；用户拍板 A=统一清除文案 / B=长按两段确认 / C=已优先行短按静默无动作 / D=D1 轻量联动；未实施）
关联文档：lib/WifiCreds/WifiCreds.h + WifiStoreLogic.h（存储契约权威；docs/WiFi配网方案.md §5 的"3 组上限/ssid0..2"口径已过时，实现批顺带补 stale 注记）、docs/开机默认方案.md（设置页现行 **14 行**——并行会话风格统一/拨轮格数/配色插行后，本文档初稿"10 行"口径已按现行代码校正）

## 1. 背景与目标（用户原始需求三项）

1. 一级设置菜单「Wi-Fi 设置」（行 0）改名 **「WiFi设置」**；
2. 其二级首行「Wi-Fi 配置」改名 **「扫码配网」**，描述（hint）改 **「手机扫码配网」**；
3. 二级新增菜单 **「已保存的网络」**：查看已存密码的网络列表，可**删除**某个 WiFi、**设置某个 WiFi 优先**。

## 2. 现状与可行性（代码事实，v1.1 按 P1-1 修正）

- 凭据仓（lib/WifiCreds）：NVS `wificreds` namespace，**WSTORE_CAP=5 组**，`rec[0]` 恒为"最近优先"；`wifiStoreDel(idx)`（删除）与 `wifiStoreTop(idx)`（置顶）**已有**（门户 Web 端管理在用，WifiProv.cpp:346/367/386），读写互斥锁齐备、写同步落盘。**存储结构与 NVS 布局零改动**，本方案纯 UI 暴露。
- **「优先」的连接语义（互审 P1-1 修正，非"所有连接方都取 [0]"）**：
  - netSvc（对时/心跳/OTA，src/main.cpp netSvcCycle）：**首试 [0]**；
  - NetRadio / Weather：**首试各自 NVS 记忆的序号 `s_wifiIdx`**（上次连成功的网络），失败后按 `(idx+1)%n` 轮换。
  - 因此「置顶=[0]」直接生效面=netSvc 首选 + 两业务**兜底轮换顺序**；网收/天气首次连接仍可能先试其记忆的网络（一次超时后轮到优先网络）。**决策点 D** 提供轻量联动选项（见 §8）。
- sim 假体（wifi_prov_stub.cpp）现状：只有 Init/Count/Get/Put/Clear/Skip*，**缺 wifiStoreDel/wifiStoreTop**（本方案补上，否则 sim 链接失败）；`wifiStoreSkipSet` 与真 API `wifiStoreSetSkip` 不同名且全仓无调用方（补假体时顺手改名对齐）。

## 3. 交互设计

### 3.1 一级设置页

- 行 0 文案「Wi-Fi 设置」→「WiFi设置」（hint「配网 / 清除」→ 建议同步改「配网 / 清除 / 管理」？——**不扩范围，hint 维持原文案**，仅行名与二级页内容变化）。其余 13 行不动。

### 3.2 二级 WiFi设置页（wifiset，3 行 → 4 行）

| 行 | 文案 | hint | 短按 |
|---|---|---|---|
| 0 | 扫码配网 | 手机扫码配网 | → 配网页（原功能不变） |
| 1 | 已保存的网络 | 查看 / 删除 / 优先 | → 三级 savedNetPage |
| 2 | 清除WiFi配置 | 清除后重启重新配网 | 两段确认全清（原功能不变） |
| 3 | 返回 | | → 一级 |

- 二级页标题同步改「WiFi设置」（SettingsUI.cpp wifiset buildScreen + 头注释 + MainMenu 引用注释）。
- 行 2 由「清除 Wi-Fi 配置」同步去空格连字符（**决策点 A**）。
- **行索引迁移清单（互审 P0-1，破坏性错位防范）**：现状「清除确认」行号 1 硬编码三处——`disarmConfirm()` 还原 `s_text[1]`、武装文案写入 `s_text[1]`、分支判定 `s_focus == 1`。插行后清除行=2，三处**必须同步迁移**；落法：新增具名常量 `#define ROW_B_CLEAR 2`（消除裸数字），事件分支改 `s_focus==1 → savedNetPage`、`s_focus==ROW_B_CLEAR → 清除`。**漏改后果**：短按「已保存的网络」会武装清除确认、再按清空全部凭据，且静态出图测不出（只有点击链暴露）——故 §4.3 配点击链回归场景。

### 3.3 三级「已保存的网络」页（savedNetPage，新增）

- 行列表 = 凭据仓实序（[0] 在首行）；**「优先」标记显示在行右 hint 列**（[0] 行 hint=「优先」，与全站"值列恒小字"层级一致；行文本不拼任何标记，互审 P1-2 统一口径）。
- **短按网络行 = 设为优先**：`wifiStoreTop(idx)` 返回 true → 列表重排（该行跳至首行）+ toast「已设为优先」+ 焦点随行落 0；返回 false（已在 [0]）→ toast「已是优先网络」（**决策点 C**）。
- **长按网络行 = 删除（两段确认）**，事件语义全表（互审 P1-3；对齐 wifiset 清除确认 + §25 电台删除两先例的并集口径）：

  | 事件 | 未武装 | 武装期（3s 窗口） |
  |---|---|---|
  | 长按网络行 | 武装：该行文本变「确认删除？」（全角问号，§25 风格） | **执行删除**：`wifiStoreDel(idx)` + toast「已删除」+ 列表重建 + 武装复位 |
  | 短按网络行 | 设为优先（同上） | **取消武装**，行文本还原（不执行任何动作，§25 电台先例） |
  | 旋转（含 HOLD_UP/DOWN） | 正常移焦点 | 取消武装 + 行文本还原 + 正常移焦点 |
  | 3s 窗口超时 | — | 保留武装文本至下一次交互：下一事件先按"超时"处理——短按/旋转=还原不执行，长按=重新武装（**不直接执行**，对齐 wifiset「超时后视为重新武装」口径） |

- **长按消费范围（互审 P1-3）**：仅网络行消费长按；「返回」行与空态提示行的长按**不消费**，仍=全局「长按回主菜单」惯例。逃逸闭环：旋转解除武装 → 返回行短按回二级 → 长按回主菜单。
- **操作后复位清单（互审 P1-3）**：删除/置顶执行后——武装标志复位、列表重建（bootRefreshRows 形态）、`s_focus` 钳位（`s_focus >= s_rowN` 时钳到 s_rowN-1，§25 电台先例）、置顶成功焦点落 0。
- 空仓（0 条）：显示提示行「无已保存网络」+ 返回行；提示行短按无动作、长按=回主菜单。
- 返回行：短按回二级。

### 3.4 关键行为说明（既有机制，写明避免误判）

- 删除/置顶**不影响当前正在运行的 WiFi 会话**（网收在播/天气在连不掉线），下一次连接序列生效；删除「当前优先」行 → 次优自动顶上（wstoreDel 后组前移语义）。
- 并发面（互审 P2-7）：UI 调用与配网任务写、netSvc 读已由仓内 `s_mu` 全量覆盖；设备端本页与配网页/门户**天然互斥**（prov 生命周期绑定 wifiProvPage 页面 create/DELETE，离页即停 AP）；进页无需刷新重读（RAM 镜像唯一真源，本页存续期内无并发写者——唯一亚秒级理论窗=配网成功 put 与本页 create 相邻，可忽略）。
- 删光全部网络 → skip 标志现状恒 false（`wifiStoreSetSkip` 无调用方）→ 重启必进首次引导配网页（needProv 判定，非新逻辑）。
- 配网成功 `wifiStorePut` 自带"同名置顶"语义（最近配置的网络自动成为 [0]），与本页置顶语义叠加自然。

## 4. 实现细节

### 4.1 SSID 显示截断（互审 P2-1 采纳：下沉纯逻辑 + native 单测）

- 行文本缓冲 `s_text[][28]`，SSID 上限 32B（可含中文 UTF-8）；hint 列方案下 SSID 可用 **27B**（27B+`\0`=28 恰好贴线，wstoreClipUtf8 注释标明）。
- 新增 **`wstoreClipUtf8(char *dst, size_t cap, const char *src)`** 落 `lib/WifiCreds/WifiStoreLogic.h`（header-only 纯逻辑）：截到 cap-1 后回退 UTF-8 边界（回退上限 ≤3 字节、4 字节序列整弃、非法字节宽容截断，语义对齐 ConfigStore ctxClipUtf8）。
- **native 单测**：test_wifistorelogic 增补边界用例——27B 恰好、25/26B 劈中文、4 字节 emoji、全 ASCII 32B、空串。
- SettingsUI 的 savedNetPage 行文本统一走 wstoreClipUtf8 收口。

### 4.2 页面实现

- SettingsUI.h 导出 `extern const AppPage savedNetPage;`；实现复用 buildScreen/renderList 骨架（wifiset 同款）+ 动态行文本（bootRefreshRows 形态：每次操作后全量重建）。
- 删除武装态 `s_savedDelArmed/s_savedDelAtMs`（s_confirmArmed 同款模式，页 create 复位；本页无弹窗定时器，page_delete_cb 注册对齐 wifiset 先例即可）。
- SettingsUI.cpp 直接调 WifiCreds API（已 include WifiCreds.h）。
- 附带注释更新：SettingsUI.cpp「bigfont 撞车行」注释（互审 P2-6）——wifiset 行文案变短后原实测撞车行边界值失真，两侧注释同步改写（sim 大字场景不重出，标注"样本已失真待下次大字战役重选"）。

### 4.3 sim 假体与场景

- wifi_prov_stub.cpp：补 `wifiStoreDel/wifiStoreTop`（直接调 wstoreDel/wstoreTop 纯逻辑）+ `wifiStoreSkipSet` 改名对齐；新增 `uiSimSeedWifiCreds(int n)`。
- 种子数据 5 条（互审 P2-5：避开 COMMON 集外字）：「家里WiFi-5G」/「Office」/「手机热点」/「宿舍」/「备用WiFi」；**反序注入**（wstorePut 前插语义，保证 [0]=家里WiFi-5G）。
- 注入时机（互审 P2-4）：`inject()` 内、`app_ui_go(&savedNetPage)` 之前，**仅 setsaved* 分支调用**（firstboot 锚点判定在 inject 之前，不受污染）。
- 新场景（frames 表 + 帧钩子 + sim/main.cpp 文件头场景注释三处登记）：
  - `setsaved`：三级页列表（3 条，[0] hint「优先」，中文 SSID 正常）；
  - `setsaved2`：长按删除确认态（行文本「确认删除？」）；
  - `setsaved3`：置顶第 2 条 + toast「已设为优先」+ 重排；
  - `setsaved4`：**删除执行链**（长按×2 → 行消失 + toast「已删除」；stderr 打印 `wifiStoreCount()` 断言 3→2，互审 P1-4——唯一破坏性路径必须有点击链场景）；
  - `setsaved0`：空仓提示态；`setsaved5`：满仓 5 条（窗口滚动 + 满员边界）；
  - `wifiset_clear`（互审 P0-1 回归锚点）：二级页旋至「清除WiFi配置」短按 → 确认文案出现在**第 3 行**（index 2）——防行索引迁移错位。
- `wifiset` 场景出二级 4 行图（手册 set_wifi 重出）。

## 5. 改动文件清单

| 文件 | 改动 |
|---|---|
| lib/WifiCreds/WifiStoreLogic.h | wstoreClipUtf8（纯逻辑） |
| test/test_wifistorelogic/ | 截断边界用例（5 组） |
| lib/SettingsUI/SettingsUI.h/.cpp | 一级/二级文案 + savedNetPage 新页 + ROW_B_CLEAR 迁移 |
| sim/wifi_prov_stub.cpp | Del/Top 假体 + SkipSet 改名 + uiSimSeedWifiCreds |
| sim/main.cpp | 6 个新场景 + frames/钩子/头注释登记 |
| docs/用户操作手册.md + tools/gen_manual_shots.py + docs/手册图 | 见 §5.1 手册清单 |
| docs/WiFi设置与已存网络方案.md | 本文档 |

### 5.1 手册逐点清单（互审 P1-5）

1. §3.1 设置表「Wi-Fi 设置」行名+hint 更新（并校正行数描述为现行值，若并行会话已同步则以现行代码为准跳过）；
2. §9 配网节两处路径口令（「Wi-Fi 设置 → Wi-Fi 配置」→「WiFi设置 → 扫码配网」）+ 增补设备端「已保存的网络」管理小节（置顶/删除操作法）；
3. §10 门户进入路径口令同步；
4. FAQ Q5/Q9 两处旧口令；
5. §15 手势速查表：加例外「已保存的网络页：长按=删除确认（回主菜单走返回链）」；
6. 图：set_main 重出（一级行名变）+ set_wifi 重出（二级 4 行）+ set_saved 新增（gen_manual_shots SHOTS 登记）。

## 6. 不做 / 边界

- **存储结构与 NVS 布局零改动**（ver=1 不动，无迁移）；配网页（wifiProvPage）、门户 Web 端、WiFi 连接重试逻辑零改动；
- 网收/天气"首试优先网络"联动不做为本期默认（决策点 D 二选一）；
- native 单测只增 wstoreClipUtf8 用例（Del/Top 已覆盖）；UI 层靠 sim 像素+点击链场景；
- 字库零扩（互审逐字核对通过）：新文案「扫码配网/手机/已保存的网络/查看/优先/确认删除/已删除/已设为优先/已是优先网络/无已保存网络/设置/手机扫码配网」全在现有字集；check_font_chars.py 把关。

## 7. 验收清单

sim（实现批出图）：
1. `wifiset`：二级 4 行新文案；2. `setsaved`：列表+「优先」hint+中文 SSID 不乱码；3. `setsaved2`：确认态文本；4. `setsaved3`：置顶重排+toast；5. `setsaved4`：删除执行链（count 3→2 断言）；6. `setsaved0`/`setsaved5`：空态/满仓滚动；7. `wifiset_clear`：清除确认文案落位 index 2（P0-1 回归锚）；8. `firstboot`（对照回归）：凭据仓空仍进配网页。

真机（并入待烧集中回归批）：
9. 存 2~3 个网络，置顶非 [0] 项 → netSvc 断电重启连接顺序跟随（网收/天气首连行为见 §8 决策点 D 口径）；10. 删除当前连接中的网络 → 会话不掉，重连用新序；11. 删光后重启回配网页；12. 门户侧删除/置顶与设备端 UI 显示一致（两端同仓）。

## 8. 决策点（请用户拍板）

- **A**（已定：是）「清除 Wi-Fi 配置」随本次统一为「清除WiFi配置」；
- **B**（已定）删除交互=长按两段确认（与电台删除一致）；
- **C**（已定：静默）对已优先行短按=无动作不提示；
- **D**（已定：D1）wifiStore 加 `wifiStoreVer()` 版本计数（put/del/top/clear 自增），NetRadio/Weather 连接序列起步快照比对、版本变了记忆序号 `s_wifiIdx` 归零重试 [0]——「设为优先后所有业务先试它」（presetVer 快照先例同款）。

## 9. 实现状态

（2026-10-11）**已实施 + PC sim 验收过，未烧录**，待用户看图点头后并入待烧集中回归批：

- 代码全落地：wstoreClipUtf8（WifiStoreLogic.h 纯逻辑）+ native 5 用例；wifiStoreVer 版本计数（四写路径自增）；NetRadio/Weather D1 联动（wifiBegin 快照比对归零）；SettingsUI 一级/二级文案 + ROW_B_CLEAR 具名常量迁移 + savedNetPage 新页（四事件全表+焦点钳位+返回行长按不消费）；stub 补 Del/Top/Ver + SkipSet 改名 + 种子注入；
- 验证：固件编译过（SUCCESS）；native 246/246 全绿（wifistorelogic 14 用例含 GBK 宽容语义）；check_font_chars 984 字全过（零扩字）；
- sim 验收图（sim/wifi_*.png，9 张）：wifiset 二级 4 行 / setsaved 列表（[0] 优先+中文 SSID）/ setsaved2 武装态 / setsaved3 置顶重排+toast / setsaved4 删除执行链（stderr 断言 count 3→2+焦点钳位）/ setsaved0 空态 / setsaved5 满仓滚动 / wifiset_clear（P0-1 锚：确认文案落位 index 2）/ firstboot 对照（仍进配网页）；
- 手册已同步：§3.1 行名、§9 路径+已保存网络小节+set_saved 图、§10 路径、FAQ Q5/Q9、§15 速查表例外；set_main/set_wifi 重出；WiFi配网方案 §5 加 stale 注记；
- 挂账：真机验收 9-12 项（§7）随待烧批。
