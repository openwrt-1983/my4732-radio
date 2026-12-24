# UI 八项优化方案（2026-10-27 批次）

> 用户八点需求，逐项方案+影响面。流程=方案→互审→实施→双 sim+native→真机逐项抓屏→四链压测（tools/auto_harness/campaign.py）→beta OTA。

## 需求 1：推送协议=关 → 主菜单不显示「音频推送」卡

**现状**：主菜单 8 数据行（0收藏/1日历天气/2时钟/3收音机/4网收/5音频推送/6设置/7关于）；网收开关关=剔卡（s_itemN=7，s_map 跳行 4，MainMenu.cpp:506-514）；推送卡恒在（:58 注释「收藏/音频推送恒在」）。协议真源=`cast_push_proto_get()`（CastService.h:42，0=OFF/1=AIRPLAY/2=DLNA；设置页设备参数 PAR_ROW_PUSH 写）。

**方案**：menu_create 剔卡段泛化——按数据行遍历，网收关跳行 4、推送关（proto==CAST_PUSH_OFF）跳行 5：

```cpp
bool netOn = uiNetRadioEnabled();
bool pushOn = (cast_push_proto_get() != CAST_PUSH_OFF);
s_itemN = 0;
for (int d = 0; d < ITEM_N; d++) {
    if (d == 4 && !netOn) continue;
    if (d == 5 && !pushOn) continue;
    s_map[s_itemN++] = (uint8_t)d;
}
```

**影响面**：s_map 全部消费者（make_card/渲染 :327/焦点动作 :540）按 s_itemN 迭代，零下游改动；焦点越界钳回既有（:515）；顶栏推送 chip 已按协议显隐（既有）不动；CastService.h 已 include（:27）。**sim 基线关键**：`s_pushDesired` 静态初值=OFF（CastService.cpp:113）→ 必须加 sim 注入钩子 `cast_sim_set_push_proto()`（SIM_BUILD 分支直写 s_pushDesired），sim/main.cpp 默认场景注入 AIRPLAY 保住 p0a 57 场景基线；新增 mmpushoff（7 卡）/mmpushdlna 断言场景。真机语义：您设备 NVS=DLNA → 卡仍在；默认出厂=OFF → 无卡（符合章程「关闭时都不显示」）。

## 需求 2：关于页右栏「固件开发上方空白」

**根因（调研实锤，sim about 场景像素取证）**：`aboutScrollApply()` 写 `lv_obj_set_y(s_aboutContent, ABOUT_VIEW_Y - s_aboutOff)`（SettingsUI.cpp:2757），但 s_aboutContent 是 **view 视口容器的子对象**（:2831），view 本身在 (140, ABOUT_VIEW_Y)——绝对坐标二次叠加=内容整体下坠 36px（实测首行「固件开发」渲染在 y≈74，视口顶 36）≈两行空白。2026-10-21 注释「固件开发=右栏第一条贴上部」即原意，当次改 ABOUT_VIEW_Y 引入回归。

**方案**：`lv_obj_set_y(s_aboutContent, -s_aboutOff)`。滚动条数学/内容高/滚动上限全不变。

**影响面**：仅关于页右栏；about 场景出图复验「首行贴视口顶」。

## 需求 3：时钟页节假日无节日→固定显示「工作日」

**现状**：ClockUI.cpp:497-512 农历节+公历节小表，无节日 fest=""（2026-10-16 旧定稿：空=胶囊占位不显字）。

**方案**：timeValid 分支末尾 `if (!fest[0]) snprintf(fest, sizeof(fest), "工作日");`。**timeValid=false 仍保持空**（无日期不显伪信息）。2026-10-16 口径被本需求取代（注释更新）。字库：工/作/日常用字，跑 check_font_chars 核对（预期已在）。

## 需求 4：固件升级页去「当前版本」行，版本号并入「检查更新」右列

**现状**：OTA_ROWS=6（VER/CHECK/MODE/CHAN/RB/BACK，SettingsUI.cpp:2173-2179）；VER 行纯展示（:2437 空分支）。

**方案**：OTA_ROWS 6→5；删 OTA_ROW_VER 及 otaRefreshRows 两行（:2197-2198）；行号重排 CHECK=0/MODE=1/CHAN=2/RB=3/BACK=4；CHECK 的 idle 无结果分支（:2222 else 空串）改为 `FW_VERSION_STRING`（编译期字面量直入，同 HINT_A 口径）——检查后仍按结果显示（发现新版本/已是最新/失败/未配置服务器/检查中）。:2437 VER 空分支删除。滚动/焦点循环走 OTA_ROWS 常量自适应。

**影响面**：OTA_ROW_VER 仅 4 引用点全在删除范围（grep 实证）；更新弹窗/升级流不涉；附录 H 文档行数口径随注释记录。

## 需求 5/6：一级菜单提示词（静态字面量）

- HINT_A[7] 设备参数：`"编码器 / 网收 / 地区 / 波段"` → `"编码器/网收/推送协议"`（用户定稿字面）
- HINT_A[6] 外观主题：`"颜色 / 字体 / 图标"` → `"主题 / 字体"`

**影响面**：零（字符全在字库——推送协议四字已在设备参数页使用；主题/字体在设置页既有文案）。

## 需求 7：网收列表页 L/R 电平条加峰值帽（缓回落）

**现状**：底栏 bufBlk（uiHexPanel 底）内三行：L 声道绿柱 y1 h6 / R 声道黄柱 y8 h6 / 缓冲 y15 h6（NetRadioUI.cpp:1745-1777）；fastTimerCb 30ms tick 插值宽度（:836-853，40%/tick 收敛）。

**方案**：加 s_capL/s_capR 两对象（h=2、圆角 1、色=uiHexFg 与绿/黄区分且随肤；建在两柱之后=z 顶层，叠在各自行顶缘 y1/y8）。fastTimerCb 内 FFT 帽同款算法（播放页 NetRadioPlayUI.cpp:697-699 先例）：

```cpp
if (s_wL >= s_capWL) s_capWL = s_wL; else if (s_capWL > s_wL) s_capWL--; /* 30ms/tick≈33px/s 缓降 */
```

（R 同款；上限 BUF_BAR_W-2 与柱同钳）。页面重开/签名复位处帽宽清零（与 s_wL 复位同点）。

**影响面**：仅列表页底栏；播放页 FFT 不动；30ms tick 两个对象 set_width 负载可忽略。

## 需求 8：启动动画 FFT 柱条跟颜色主题

**现状**：BootAnim.cpp 固定色 COL_BG=0x0D0F16 / COL_AMBER=0xFFB300（柱）/ COL_YELLOW=0xFFD640（帽）/ COL_FG / COL_HINT（:31-34）。

**方案（整屏跟肤——只换柱色不可行的证据）**：浅色肤 data/fg 是深色（iPod 银 fg=0x14171C、data=0x2E86C8），固定深底上不可读；LCD 单色肤经 uiHex* 访问器内建 mono 映射。故全套替换：BG→uiHexBg()、柱→uiHexData()、帽→uiHexWinFg()、标题→uiHexFg()、副标题/版本→uiHexDim()。create 期一次性取色（启动期皮肤不变，零逐帧开销）。**时序已验证**：uiSkinSet(disp_skin())（main.cpp:1351）先于 bootanim 页创建（:1429+）。琥珀肤 data=0xE8C820 ≈原黄色观感延续。

**影响面**：仅启动动画页（含 sim boot 场景基线图更新）；闹钟唤醒跳过动画路径零改动（对象不创建）。

## 测试计划

1. **native**：既有全量回归（本轮无新纯逻辑模块）
2. **sim**：双 sim 重编（强制纪律）；新增/更新场景——mmpushoff/mmpushdlna（需求1）、about（需求2 断言首行贴顶）、clockfest（需求3）、setota（需求4 五行+版本号）、netvu（需求7 帽）、boot（需求8 跟肤，skin 注入两档）；**p0a 基线 57 场景重出对账**（mm* 因注入 AIRPLAY 应零 diff；about/boot 预期 diff=本次需求）
3. **真机**：八项逐条抓屏（'P' 已修不再重启）+ FM/网收/推送冒烟
4. **压测**：tools/auto_harness/campaign.py 四链矩阵（§7.30 SOP：零 panic+bootcnt PASS+开机四档）
5. **beta OTA**：全绿后 release_fw.py + ota_publish --channel beta

## 风险清单

- R1 需求1 剔卡泛化后两开关组合矩阵（8/7/6 卡）焦点越界——钳回既有+s_map 遍历构造天然正确；sim 三场景断言
- R2 需求2 滚动到底/回弹视觉——about 场景滚动帧断言
- R3 需求4 OTA 行号重排漏改引用——符号 grep **+ 行号字面量 grep**（互审 P1-3：check_ota_rows.py/bigfont_otaset/setotachan 三处位置耦合资产同改）
- R4 需求7 帽与柱同宽时视觉重合——帽=柱右端**竖标**形态（互审 P1-4），capW<2 隐藏
- R5 需求8 闹钟直启路径（跳过动画）不创建对象零影响；boot 场景基线预期 diff

## 互审记录与修订（2026-10-27，opt-review-ds4pro PASS-WITH-NITS：0P0+6P1+13P2 全吸收）

- **P1-1 采纳**：删 sim 注入钩子设计——radio_stub s_apEn/Dlna enabled 双开迁移已使 sim 默认=AIRPLAY，基线零 diff；OFF/DLNA 场景用既有 cast_set_push_proto()。
- **P1-2 采纳**：出厂语义=**AirPlay**（双协议默认开→迁移保留 AirPlay），非 OFF；「协议=关→卡消失」仅在用户显式关闭后成立。
- **P1-3 采纳**：check_ota_rows.py 行号重排（RB 3/CHAN 2）+ sim bigfont_otaset 4格→3格、setotachan/setotachansw 3格→2格 + 断言补「CHECK idle 显示版本号」。
- **P1-4 采纳**：VU 帽=柱右端竖标（x=capW-2, w=2, h=6），capW<2 隐藏。
- **P1-5 采纳**：柱色=uiHexBrand()（玄金肤 0xFFB300 与现 COL_AMBER 位级相同=用户定稿观感不变）、帽=uiHexFg()、版本号=uiHexFg2()（宣纸对比度，P2-13）。
- **P1-6 采纳（既有缺陷顺手修）**：uiLcdGridApply 加 lv_is_initialized() 门 + main.cpp lv_init 后补调 uiSkinSet(disp_skin())——宣纸肤启动期 NULL 解引用隐患。
- P2 全收：注释更新（:58/:99-100）、补 mmpushoff_netoff 6 卡场景、焦点按数据行重锚（5 行实现）、create 期取态语义注释、clk/clkfest 既有场景做断言、p0a 预期 diff 清单补 setota/bigfont_otaset/bootnet/firstboot、版本可见性后移显式承认、HINT 字面=用户定稿仅确认、VU tick 实为 20ms（1px/tick=50px/s 缓于 FFT 100px/s）、netCreate 清零 s_w*/帽、LCD 肤帽色=fg 非区分（单色纪律）、uiHex* 为表内直取非内建 mono（措辞修正）。
- P2-3 焦点重锚：menu_create 重建 s_map 前先经旧 s_map 反查当前焦点的数据行，重建后定位新逻辑位（找不到才钳 0）。
