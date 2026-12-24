# 轮盘去除 NET 项方案（网收↔收音机切换退出轮盘）

> 2026-11-05 用户定案。目标形态：
> ① 传统收音机页轮盘**只剩频段切换**（20 项，NET 项删除）；
> ② **网收页没有轮盘**（呼出入口禁用——双击与菜单「波段」在网收页不再开轮盘/兜底列表）；
> ③ 网收↔收音机切换回归主菜单（既有应用图标通道），轮盘职责=收音机页内频段选择器。
> 流程：方案 → 互审 → 实施 → sim/真机 → beta OTA。

## 1. 现状结构（代码核实）

| 部件 | 现状 | 位置 |
|---|---|---|
| 轮盘 N | `uiNetRadioEnabled() ? BAND_COUNT+1 : BAND_COUNT`（21/20 动态） | RadioUiWheel.cpp:874 |
| NET 逻辑项 | `WHEEL_NET_ITEM = BAND_COUNT`（环形 ALL 之后、VHF 之前）；落地=`app_ui_go(netRadioPage)`+keep-open 带盘跳页 | :58/:992-1001 |
| 跟随制分叉 | NET 项/hook 场景走停稳 400ms（`WHEEL_SETTLE_CROSS`）；纯波段路径转动即落地 | :314/:625 |
| 网收页入口 | 双击（NU_NORMAL/NU_PLAY 两处）+菜单「波段」→ `uiBandMenuOpenAt(BAND_COUNT)`（焦点=NET），hook=`netBandApply`（停流→跳收音机页落波段） | NetRadioUI.cpp:1205/:1355/:1511/:781 |
| keep-open 链 | `s_keepOpen`/`wheelGoWatch`/`uiWheelKeepOnce`/`s_pendingRadioBand` 挂起协议（网收页带盘跳回收音机页） | RadioUiWheel.cpp:972-1023/NetRadioUI:803-817 |
| 兜底列表 | N=BAND_COUNT+1 同款 NET 项+hook 路径 | RadioUiBandList.cpp:34/:258/:387 |
| 网收页状态位 | `NU_WHEEL/NU_BANDLIST`（轮盘/列表在场的事件路由） | NetRadioUI.cpp:599-606 |

## 2. 改动设计

### 2.1 轮盘去 NET 项（RadioUiWheel.cpp）

- `s_wheelN = BAND_COUNT` 恒定（删 `uiNetRadioEnabled()` 动态定格与 include）；
- 删 `WHEEL_NET_ITEM` 宏与 `wheelApplyFocus` 的 NET 分支（:992-1001 整块）；
- `wheelSettleMs()`（:314）：删 `s_focus == WHEEL_NET_ITEM` 判据（hook 判据随 §2.3 一并消失后该函数收敛为恒 `WHEEL_SETTLE_LOCAL`——直接内联/保留常量）；
- `uiWheelMove`（:625）：删 `s_focus != WHEEL_NET_ITEM && !s_bandApplyHook` 条件——纯波段路径恒转动即落地；
- 卡片绑定/几何（N=20 回绕）自动随 s_wheelN 收敛，零额外改；
- **keep-open 链退役**：`s_keepOpen`/`wheelGoWatch` 的 keep 分支/`uiWheelKeepOnce`——唯一使用者是 NET 跳页与 hook 跳页（均删）→ watch 收敛为「无关切页必收盘」（原有默认行为），`uiWheelKeepOnce` 函数与 `app_ui_set_go_watch` 注册保留但恒走收盘分支（评估后：**删除 keep 旗与 KeepOnce 导出**，AppUI 的 watch 机制保留——其他页未来可用）。注意：`uiWheelKeepOnce` 被 NetRadioUI:810 调用（挂起协议），随 §2.3 一起删。

### 2.2 hook（s_bandApplyHook）整链退役

`uiWheelSetBandApply`/`uiWheelBandApplyGet`/`s_bandApplyHook` 唯一注册者是网收页 `netBandApply`——网收页不再呼轮盘 → hook 链删除（RadioUiWheel.cpp:941-942、`wheelApplyFocus` 的 hook 分支 :1004-1009、`uiWheelOpen` 的清 hook 行 :773、兜底列表同款）。

### 2.3 网收页入口禁用（NetRadioUI.cpp）

- 双击两处（:1350-1355 NU_NORMAL、:1505-1511 NU_PLAY）：删 `uiBandMenuOpenAt` 调用——NU_NORMAL 双击=无操作（或按用户习惯映射无操作即可）；NU_PLAY 双击=无操作；
- 菜单「波段」项（:1205）：网收页菜单的「波段」入口**删除菜单项**（菜单构建处查该条目；若菜单是通用表驱动，网收页语境过滤掉该项）；
- `netBandApply`/`s_pendingRadioBand`/`s_switchAt` 挂起协议（:781-817 fastTimerCb 的跳页块）整块删除；
- `NU_WHEEL/NU_BANDLIST` 状态位与 refreshTimerCb 的盘/列表在场清理（:599-606）：入口消失后不可达——保留状态位枚举与防御性清理行（零成本防御）或删除（评估：**保留枚举、删 unreachable 分支**，防未来复用踩坑注释说明）。
- 网收页 include 清理（uiWheelIsOpen/uiBandListIsOpen 等仍被通用 tick 用则保留——`uiWheelTick()` :602 是跨页驱动，盘只可能从收音机页带过来（keep-open 删除后不可能跨页存活）→ `uiWheelTick` 调用与守卫可删；**保守：保留 uiWheelTick 调用**（幂等空转，防漏网场景盘滞留），删 NU_WHEEL 状态迁移行）。

### 2.4 兜底列表同口径（RadioUiBandList.cpp）

- N=BAND_COUNT 恒定（删 :34/:258/:387 的 +1 与 uiNetRadioEnabled 判定）；
- 列表项渲染/落地的 NET 分支与 hook 路径（:470 附近）删除。

### 2.5 不动项

- 主菜单（5 槽环）不动——网收↔收音机切换通道；
- 收音机页轮盘交互（双击呼出/跟随制/3s 自动关/内存门拦→兜底列表）全保留；
- `app_ui_set_go_watch` 机制保留（观察者恒收盘=默认行为）；
- sim 场景（轮盘出图）随 N 变化自动适配，回归跑一遍出图。

## 3. 风险与回归面

1. **几何回绕**：N=21→20 后半圆轮盘的卡位/标签几何自动重算（`steadyAll`/`cardBind` 以 N 为参）——sim 出图回归确认无错位；
2. **事件路由**：网收页 NU_WHEEL 删除后，若历史时序有盘残留（如切换瞬间）——wheelGoWatch 恒收盘兜底 ✓；
3. **菜单「波段」删除**：网收页菜单项表改动的回归（菜单焦点序号/按键导航）；
4. **挂起协议删除**：`s_pendingRadioBand` 在 PP 钟其他读者——grep 全量核对零残留；
5. keep-open 删除后 `app_ui_set_go_watch(wheelGoWatch)` 的调用序（OpenAt 注册）保留——watch 内 keep 分支删除。

## 4. 测试

- sim：轮盘场景出图（N=20 几何）、网收页双击无轮盘、菜单无「波段」项；
- 真机（COM44）：收音机页双击开轮盘=20 频段无 NET、转动跟随落地、3s 自动关；网收页双击=无反应、菜单无波段项；主菜单↔两应用切换正常；轮盘内存门拦→兜底列表同口径；
- 回归：轮盘切频段出声正常（v7 边沿序不受影响）。

## 5. 改动面

| 文件 | 改动 |
|---|---|
| lib/RadioUI/RadioUiWheel.cpp | N 恒定/删 NET 分支/删 keep-open/删 hook 链/settle 收敛 |
| lib/RadioUI/RadioUiBandList.cpp | N 恒定/删 NET 项与 hook 路径 |
| lib/RadioUI/RadioUI.cpp | :2241 hook 清理行等引用点同步 |
| lib/NetRadioUI/NetRadioUI.cpp | 双击两处禁用/菜单项删/挂起协议删/NU_WHEEL 清理 |
| lib/RadioUI/RadioUiPriv.h | uiWheelSetBandApply/uiWheelKeepOnce 等声明删 |
| sim | 场景回归（自动适配） |


## 6. 实施状态（2026-11-05 收官）

全部落地并真机自测通过（COM44）：T1 轮盘 20 项转动即落地（3 刀 bandSwitch 640/491/490ms）；
T2 网收页双击×2 零 OpenAt（入口禁用实证）；T3 网收菜单 8 项开合存活。
互审 FAIL→吸收：验证资产迁移（sim 12 场景退役/菜单步数 4→3、7→6/check_wheel_arc 4e/4f/4i 节退役/手册图 wheelnet 删）+
netCreate hook 注册塌缩+MENU_ICONS 数组对齐+越界日志哨兵。
NU_WHEEL/NU_BANDLIST 整枚举删（编译器兜底残留引用）；keep-open/hook/挂起协议全链退役。
