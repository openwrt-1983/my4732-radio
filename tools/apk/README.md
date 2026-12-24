# MyRadio 遥控 APK 壳（2026-11-15）

纯容器：单 Activity + WebView 加载 RC 页面活站（NAS 公网 `/rc/index.html`）。
**页面更新零发版**——壳不装任何业务内容，固件/页面/壳三者独立升级，无"分裂"面。

## 产物

`MyRadio-rc-v1.1.apk`（~41KB，自签 release；v1.0 为初版）——拷到手机安装（允许未知来源）。
入口 URL 写死在 `java/local/myradio/rc/MainActivity.java` 的 `HOME_URL`（改后重跑 build.py）。

## 空白页修复要点（v1.1，2026-11-18）

用户报障「第一次能正常打开，之后大概率空白且不能刷新」。根因与对策：

1. **去掉 saveState/restoreState**：进程被系统回收后 restoreState 常恢复出空白渲染
   （WebView 渲染进程已死），且无兜底加载。页面是固定 URL 的 SPA，恢复状态无意义 →
   一律 `loadUrl` 重载。
2. **加载失败不再白屏**：WebViewClient 主框架错误回调（网络错/HTTP 错）+ 12s 超时看门狗，
   自动重试 2 次；仍失败显示深色错误面板：「重试」+「清除缓存重载」（自救路径，会清设备记忆）。
3. **渲染进程崩溃/后台被回收**：`onRenderProcessGone` 销毁旧 WebView、重建并重新加载
   （返回 true 不让系统杀 App）。这是「singleTask 常驻 + 手机内存回收」场景下的永久空白来源。
4. **假成功识别**：`onPageFinished` 后校验页面标记 `body.rc-app`，不通过（旧缓存页/代理页/
   脚本未执行）同样进错误面板。
5. WebView/根视图背景用页面同色深灰（`#131110`），消除启动白闪。

**已实测**（MuMu 模拟器 Android 12，2026-11-18）：正常启动渲染 ✓／force-stop 重启不空白 ✓／
不可达 URL 显示错误面板（重试+清除缓存重载）✓／HTTP 200 但非本页内容显示「页面脚本未就绪」✓。

## 构建坑（必读）

build-tools 34 的 d8（R8 8.2.2）打在以下两类 class 上会崩
`NPE: Cannot invoke "String.length()" because "<parameter1>" is null`：

- **匿名内部类**（`new View.OnClickListener(){...}`，inner_name_index=0）；
- **带泛型签名的嵌套类**（如 `implements ValueCallback<String>`，编译器桥方法/Signature）。

因此壳代码只允许**具名静态嵌套类 + 原始类型接口**（如 `implements ValueCallback`，
`onReceiveValue(Object)`）。新增代码时勿用匿名类/泛型回调，否则 build.py 在 d8 步必败。

## 构建前提

| 项 | 值 |
|---|---|
| JDK | 21（`JAVA_HOME` 现指 dbeaver 自带 jdk-21.0.10，可用） |
| SDK | `sdk/`（build-tools 34.0.0 + platforms/android-34；首次按下述两包手工解压） |
| Gradle/AGP | **不需要**（手工流水线：aapt2→javac→d8→zip→zipalign→apksigner） |

SDK 布局（从 dl.google.com/android/repository 手动下载后解压；build-tools zip 有顶层目录需上提一层）：

```
sdk/build-tools/34.0.0/{aapt2.exe,d8.bat,zipalign.exe,apksigner.bat,...}
sdk/platforms/android-34/android.jar
```

来源包：`build-tools_r34-windows.zip`、`platform-34-ext7_r03.zip`（android-34 平台）。

## 构建

```
python tools/apk/build.py
```

首跑自动生成 `release.keystore` 与随机签名密码（存 `tools/apk/.ks_pass`，均不入库；
可用环境变量 `MYRADIO_KS_PASS` 覆盖密码）。丢失=重签换证书，用户需卸载重装。
> 迁移提示：旧版构建脚本曾使用固定密码，若你手中已有旧 keystore，构建前设
> `MYRADIO_KS_PASS` 为其原密码，或删除 `release.keystore` 重新生成。

## HTTP 链要点（勿删）

- Manifest `usesCleartextTraffic="true"`：全链 http（设备 API + NAS 站点），Android 9+ 默认禁明文
- WebView `MIXED_CONTENT_ALWAYS_ALLOW`：页面今后上 HTTPS 时 fetch 设备 HTTP API 仍可用
- `domStorageEnabled`：设备记忆/localStorage 缓存依赖

## 版本管理

壳版本在 `AndroidManifest.xml`（versionCode/versionName）——壳行为不变就不升；
改了壳代码（如入口 URL/权限）才升。v1.1（versionCode=2）为空白页修复版，
minSdk 由 24 提到 26（`onRenderProcessGone` 需要）；同签名可直接覆盖安装（无需卸载）。
