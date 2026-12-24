# MyRadio RcDesk（桌面托盘远程控制）

Windows 常驻托盘程序：内嵌 MyRadio 远程控制页面（与手机/APK 同一套页面），控制收音机。
**绿色单 exe**：静态 CRT，不装 VC 运行库；唯一系统组件是 Windows 自带 WebView2
（Win10 1803+/Win11 预装；缺失时提示并回退默认浏览器，托盘仍可驻留）。

窗口为**无边框圆角**（Win11 DWM 圆角 + 阴影），顶部 28px 独立标题条（页面之外，页面样式零改动）：
拖拽移动、四边可缩放、`—` 最小化、`×` 隐藏到托盘。

方案与互审记录：[docs/远程控制桌面托盘程序方案.md](../../docs/远程控制桌面托盘程序方案.md)

## 使用

1. 双击 `MyRadioRcDesk.exe`：托盘出现 + 无边框圆角窗口显示；
2. 页面内「发现设备」→ 选设备 → 正常控制（FM/网收/播客/网盘全功能）；
3. 顶部 28px 控制条：空白处拖动窗口、拖窗口边缘缩放、`—` 最小化、`×` 隐藏到托盘；
4. 右键托盘菜单：显示/隐藏、重新加载、重建 WebView、置顶、开机自启（HKCU Run）、
   清除缓存并重启、打开日志目录、编辑配置、退出。

首次运行在 exe 旁生成：

```
rcdesk-data/   WebView2 用户数据（本地存储、缓存、logs/rcdesk.log）
rcdesk.ini     页面 URL、窗口位置、置顶状态
```

exe 目录不可写时（Program Files/只读介质）、或 exe 位于 UNC/映射网络盘、或位于 OneDrive
同步目录时，自动改用 `%LOCALAPPDATA%\MyRadioRcDesk`（WebView2 用户数据不支持网络路径）。
**可写 U 盘保持随盘绿色**（ini/数据跟 exe 走）。换机只需拷 exe（配置/缓存自动重建）。

## 配置

`rcdesk.ini`：

```ini
url=http://ieomkg.myds.me:20001/rc/index.html
topmost=0
x=100
y=100
w=420
h=828
```

- 页面 URL 必须与设备 OTA `base_url` **同源**（设备端 `rcOriginAllowed` 精确匹配）；
  默认值与 APK 壳 `HOME_URL` 一致，页面更新零发版；
- 页面保持 HTTP（HTTPS 页面访问设备 HTTP API 会被混合内容/LNA 拦截）。

## 构建

环境：Rust stable ≥1.90（tray-icon 要求）、MSVC 工具链（VS2022 C++）。

```bash
python gen_icon.py       # 由 assets/icon_master.png 生成 icon.ico + icon32/64.rgba
python build.py          # cargo build --release --locked → dist/MyRadioRcDesk.exe
```

图标：`assets/icon_master.png`（B 复古收音机）→ `assets/icon.ico` 由 `build.rs`（winresource）
嵌入 exe 资源（资源管理器文件图标）；窗口/任务栏用 64px RGBA，托盘用 32px。**已固定到任务栏的
旧快捷方式会缓存旧图标，需取消固定再重新固定才会更新。**

- `.cargo/config.toml` 固定 `-C target-feature=+crt-static`（静态 CRT，dumpbin 实测无
  vcruntime/msvcp 依赖）；WebView2Loader 由 `webview2-com-sys` 静态链入，无需附加 DLL；
- release 实测体积 **0.84MB**（opt-level=z + LTO + panic=abort + strip，含 exe 图标资源）；
- 国内网络可用 rsproxy 镜像（rustup 与 crates 均可）：
  `RUSTUP_DIST_SERVER=https://rsproxy.cn RUSTUP_UPDATE_ROOT=https://rsproxy.cn/rustup rustup update stable`。

## 排障

- 日志：`rcdesk-data/logs/rcdesk.log`（1MB 轮转），托盘菜单可直接打开目录；
- 页面白屏/加载失败：12s 看门狗自动重试 2 次，之后显示错误面板（重试/清缓存/退出）；
- 渲染进程异常：页面 3s IPC 心跳，可见态 12s 无心跳自动重建 WebView；
- 隐藏到托盘：宿主显式调用页面 `__rcdeskSetHidden`，并注入 EventSource 兜底
  （旧版 NAS 页面隐藏期也不会占住设备唯一 SSE 槽；唤出后页面 5s 保活自动重连）；
- WebView2 缺失：弹窗提示 + 默认浏览器打开页面 + 托盘保留；
- 页面请求全失败但设备可达：检查页面源与设备 OTA base_url 是否同源（白名单）。
