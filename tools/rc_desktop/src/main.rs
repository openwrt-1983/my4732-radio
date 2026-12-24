#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

//! MyRadio RcDesk —— 桌面常驻托盘 + WebView2 内嵌远程控制页面。
//! 方案：docs/远程控制桌面托盘程序方案.md（v1.1，互审 PASS-WITH-NITS 已采纳）。

mod config;
mod logger;
mod win32x;

use std::time::{Duration, Instant};

use tao::dpi::{LogicalSize, PhysicalPosition};
use tao::event::{Event, WindowEvent};
use tao::event_loop::{ControlFlow, EventLoopBuilder, EventLoopProxy};
use tao::platform::run_return::EventLoopExtRunReturn;
use tao::platform::windows::WindowExtWindows;
use tao::window::{Icon as WindowIcon, Window, WindowBuilder};
use tray_icon::menu::{CheckMenuItem, IsMenuItem, Menu, MenuEvent, MenuId, MenuItem, PredefinedMenuItem};
use tray_icon::{Icon, MouseButton, MouseButtonState, TrayIcon, TrayIconBuilder, TrayIconEvent};
use wry::dpi::{PhysicalPosition as WryPos, PhysicalSize as WrySize};
use wry::{PageLoadEvent, Rect, WebContext, WebView, WebViewBuilder, WebViewBuilderExtWindows};

use config::Config;

const APP_TITLE: &str = "MyRadio 遥控";
const WINDOW_W: f64 = 420.0;
/// 28px 独立标题条（页面外）+ 800px 页面内容
const WINDOW_H: f64 = 828.0;
const STRIP_H: f64 = 28.0;
const WATCHDOG: Duration = Duration::from_secs(12);
const RETRY_MAX: u32 = 2;
const HB_TIMEOUT: Duration = Duration::from_secs(12);
const REBUILD_GUARD: Duration = Duration::from_secs(20);

#[derive(Debug, Clone)]
enum UserEvent {
    Ipc(String),
    PageStarted(String),
    PageFinished(String),
}

#[derive(PartialEq, Clone, Copy)]
enum Mode {
    Normal,
    Error,
}

struct Ui {
    cfg: Config,
    exe: std::path::PathBuf,
    window: Window,
    webview: Option<WebView>,
    /// 页面外 28px 标题条（独立 WebView，不碰页面 DOM/CSS）
    strip: Option<WebView>,
    _strip_context: Option<WebContext>,
    context: Option<WebContext>,
    proxy: EventLoopProxy<UserEvent>,
    _tray: Option<TrayIcon>,
    has_tray: bool,
    exit_requested: bool,
    exit_handled: bool,
    mi_top: Option<CheckMenuItem>,
    mi_auto: Option<CheckMenuItem>,
    ids: Ids,
    ready: bool,
    mode: Mode,
    load_start: Instant,
    retries: u32,
    hidden: bool,
    dirty: bool,
    last_save: Instant,
    last_hb: Instant,
    last_rebuild: Instant,
    pending_wv_hide: Option<Instant>,
    was_minimized: bool,
}

struct Ids {
    toggle: MenuId,
    reload: MenuId,
    rebuild: MenuId,
    top: MenuId,
    auto: MenuId,
    clear: MenuId,
    logs: MenuId,
    edit: MenuId,
    exit: MenuId,
}

fn main() {
    std::panic::set_hook(Box::new(|info| {
        logger::log(format!("PANIC: {}", info));
    }));

    let Some(_mutex) = win32x::acquire_single_instance() else {
        // 二次启动：唤出已有实例（互审 P2-2：首实例窗口可能还没建好，重试 3s）
        let _ = win32x::activate_existing(APP_TITLE);
        return;
    };

    let cfg = Config::load();
    if !cfg.ini_path.exists() {
        cfg.save(); // 首启生成可编辑的 ini（菜单「编辑配置」不再指向不存在的文件）
    }
    logger::init(&cfg.data_dir.join("logs"));
    logger::log(format!(
        "=== MyRadioRcDesk v{} 启动 base={} url={} ===",
        env!("CARGO_PKG_VERSION"),
        cfg.base_dir.display(),
        cfg.url
    ));
    match wry::webview_version() {
        Ok(v) => logger::log(format!("WebView2 Runtime: {}", v)),
        Err(e) => logger::log(format!("WebView2 Runtime 查询失败: {}", e)),
    }

    // 清缓存标记：上一轮“清除缓存并重启”留下的，先删 UDF 再建 WebView
    if cfg.clear_cache_marker().exists() {
        let _ = std::fs::remove_dir_all(&cfg.data_dir);
        let _ = std::fs::create_dir_all(&cfg.data_dir);
        let _ = std::fs::remove_file(cfg.clear_cache_marker());
        // 日志目录刚被一起删掉：重新 init，否则本轮会话日志静默丢失
        logger::init(&cfg.data_dir.join("logs"));
        logger::log("检测到清缓存标记：已删除 rcdesk-data 并重建");
    }

    let exe = std::env::current_exe().unwrap_or_default();
    let start_hidden = std::env::args().any(|a| a == "--tray");

    // 开机自启路径自愈（exe 搬过家）；可移动/网络介质上直接清除自启
    if win32x::autostart_enabled() {
        if win32x::on_removable_media(&exe) {
            let ok = win32x::autostart_set(false, &exe);
            logger::log(if ok {
                "检测到可移动/网络介质，已清除开机自启"
            } else {
                "检测到可移动/网络介质，但清除开机自启失败"
            });
        } else {
            let want = format!("\"{}\" --tray", exe.display());
            if win32x::autostart_command().as_deref() != Some(want.as_str()) {
                let _ = win32x::autostart_set(true, &exe);
                logger::log("开机自启路径已自愈");
            }
        }
    }

    let mut event_loop = EventLoopBuilder::<UserEvent>::with_user_event().build();
    let proxy = event_loop.create_proxy();

    let icon_tray = include_bytes!("../assets/icon32.rgba").to_vec();
    let icon_window = include_bytes!("../assets/icon64.rgba").to_vec();
    let window_icon = WindowIcon::from_rgba(icon_window, 64, 64).ok();

    // 互审 P1-2：LogicalSize + 工作区钳制（150% 缩放不会掉进 360px 窄屏档）
    let (ww, wh) = initial_logical_size(&event_loop, &cfg);
    let window = WindowBuilder::new()
        .with_title(APP_TITLE)
        .with_inner_size(LogicalSize::new(ww, wh))
        .with_min_inner_size(LogicalSize::new(320.0, 420.0))
        .with_window_icon(window_icon)
        .with_visible(!start_hidden)
        .with_decorations(false)
        .with_resizable(true)
        .build(&event_loop)
        .expect("创建主窗口失败");
    win32x::round_corners(window.hwnd());
    let (main_bounds, strip_bounds) = chrome_bounds(&window);

    if let Some((x, y)) = cfg.pos {
        window.set_outer_position(PhysicalPosition::new(x, y));
        clamp_window(&window);
    }
    window.set_always_on_top(cfg.topmost);

    // WebView2 上下文（UDF 在 exe 同级 rcdesk-data；不可写时已在 Config 层回退）
    let mut context = WebContext::new(Some(cfg.data_dir.clone()));
    let webview = match build_webview(&window, &mut context, &cfg.url, proxy.clone(), main_bounds) {
        Ok(wv) => Some(wv),
        Err(e) => {
            logger::log(format!("WebView2 初始化失败: {}", e));
            win32x::message_box(
                "WebView2 内核不可用（可能未安装或版本过旧）。\n\
                 程序会继续驻留托盘，并先用默认浏览器打开控制页。\n\
                 安装 Microsoft Edge WebView2 Runtime 后可在托盘菜单「重新加载页面」重试。",
                APP_TITLE,
            );
            win32x::open_url(&cfg.url);
            None
        }
    };
    // 标题条用独立 WebView2 environment：wry 同一 WebContext 不能复用建第二个
    // controller（实测 HRESULT 0x8007139F）；UDF 放 rcdesk-data/strip-ui，清缓存一并删。
    let mut strip_context = WebContext::new(Some(cfg.data_dir.join("strip-ui")));
    let strip = match build_strip(&window, &mut strip_context, proxy.clone(), strip_bounds) {
        Ok(sv) => Some(sv),
        Err(e) => {
            logger::log(format!("标题条 WebView 创建失败: {}", e));
            None
        }
    };
    if strip.is_none() {
        // 降级：恢复系统标题栏 + 主页面占满客户区，保证仍有最小化/关闭/拖拽
        logger::log("标题条不可用：回退系统标题栏 + 页面全高");
        let _ = window.set_decorations(true);
        if let Some(wv) = &webview {
            let s = window.inner_size();
            let full = Rect {
                position: WryPos::new(0, 0).into(),
                size: WrySize::new(s.width, s.height).into(),
            };
            let _ = wv.set_bounds(full);
        }
    }
    if let Some(wv) = &webview {
        let _ = wv.focus();
    }

    let (mi_toggle, mi_reload, mi_rebuild, mi_top, mi_auto, mi_clear, mi_logs, mi_edit, mi_exit) = build_menu(
        cfg.topmost,
        win32x::autostart_enabled(),
    );
    let ids = Ids {
        toggle: mi_toggle.id().clone(),
        reload: mi_reload.id().clone(),
        rebuild: mi_rebuild.id().clone(),
        top: mi_top.id().clone(),
        auto: mi_auto.id().clone(),
        clear: mi_clear.id().clone(),
        logs: mi_logs.id().clone(),
        edit: mi_edit.id().clone(),
        exit: mi_exit.id().clone(),
    };

    let menu = Menu::new();
    let sep1 = PredefinedMenuItem::separator();
    let sep2 = PredefinedMenuItem::separator();
    let sep3 = PredefinedMenuItem::separator();
    let _ = menu.append_items(&[
        &mi_toggle as &dyn IsMenuItem,
        &mi_reload,
        &mi_rebuild,
        &sep1,
        &mi_top,
        &mi_auto,
        &sep2,
        &mi_clear,
        &mi_logs,
        &mi_edit,
        &sep3,
        &mi_exit,
    ]);

    let tray = TrayIconBuilder::new()
        .with_menu(Box::new(menu))
        .with_tooltip(APP_TITLE)
        .with_icon(Icon::from_rgba(icon_tray, 32, 32).expect("托盘图标"))
        .with_menu_on_left_click(false) // 互审 P2-1：左键走显示/隐藏，不弹菜单
        .build();

    let tray = match tray {
        Ok(t) => Some(t),
        Err(e) => {
            logger::log(format!("托盘创建失败: {}", e));
            win32x::message_box("托盘图标创建失败，程序将以普通窗口运行。", APP_TITLE);
            None
        }
    };

    let has_tray = tray.is_some();
    let mut ui = Ui {
        cfg,
        exe: exe.clone(),
        window,
        webview,
        strip,
        _strip_context: Some(strip_context),
        context: Some(context),
        proxy,
        _tray: tray,
        has_tray,
        exit_requested: false,
        exit_handled: false,
        mi_top: Some(mi_top),
        mi_auto: Some(mi_auto),
        ids,
        ready: false,
        mode: Mode::Normal,
        load_start: Instant::now(),
        retries: 0,
        hidden: start_hidden,
        dirty: false,
        last_save: Instant::now(),
        last_hb: Instant::now(),
        last_rebuild: Instant::now() - REBUILD_GUARD,
        pending_wv_hide: None,
        was_minimized: false,
    };
    // --tray 但托盘创建失败：隐藏后无法找回，强制显示
    if ui.hidden && !ui.has_tray {
        ui.hidden = false;
        ui.window.set_visible(true);
        logger::log("--tray 启动但托盘不可用，强制显示窗口");
    }

    logger::log("主循环进入");
    let _ = event_loop.run_return(move |event, _target, control_flow| {
        *control_flow = ControlFlow::WaitUntil(Instant::now() + Duration::from_millis(200));

        match event {
            Event::WindowEvent { event, .. } => match event {
                // tao 0.37 的 CloseRequested 是单元事件（WM_CLOSE 已被 tao 吃下、
                // 不会自动销毁窗口）：这里直接隐藏到托盘
                WindowEvent::CloseRequested => {
                    if ui.has_tray {
                        hide_window(&mut ui);
                    } else {
                        // 托盘创建失败（已提示普通窗口运行）：关闭即退出，否则窗口消失无法找回
                        ui.exit_requested = true;
                    }
                }
                WindowEvent::Resized(_) => {
                    ui.dirty = true;
                    apply_bounds(&ui);
                }
                WindowEvent::ScaleFactorChanged { .. } => {
                    ui.dirty = true;
                    apply_bounds(&ui);
                }
                WindowEvent::Moved(_) => {
                    ui.dirty = true;
                }
                _ => {}
            },
            Event::UserEvent(ev) => {
                match ev {
                    UserEvent::Ipc(msg) => handle_ipc(&mut ui, &msg),
                    UserEvent::PageStarted(url) => {
                        logger::log(format!("页面开始加载: {}", url));
                        // wry 对 data: URL 的错误页回调是空串；这类导航不能把
                        // 错误模式重置回 Normal，否则看门狗会每 12s 重写错误页
                        let error_page = url.is_empty() || url.starts_with("data:");
                        if !error_page {
                            ui.load_start = Instant::now();
                            ui.ready = false;
                            ui.mode = Mode::Normal;
                        }
                    }
                    UserEvent::PageFinished(url) => {
                        logger::log(format!("页面加载完成: {}", url));
                        // 隐藏态启动（--tray）或隐藏期间发生导航：页面新文档按可见启动，
                        // 这里补一次隐藏钩子（否则设备壳 URL 会在隐藏期继续轮询/连 SSE）
                        if ui.hidden {
                            if let Some(wv) = &ui.webview {
                                let _ = wv.evaluate_script(
                                    "window.__rcdeskHostHidden=true; window.__rcdeskSetHidden && window.__rcdeskSetHidden(true)",
                                );
                                // --tray 首启时 WebView 仍是可见创建的：补一次不可见，省渲染
                                let _ = wv.set_visible(false);
                            }
                        }
                    }
                }
            }
            _ => {}
        }

        if ui.exit_requested {
            if !ui.exit_handled {
                ui.exit_handled = true;
                save_position(&mut ui);
                // run_return 前显式 drop，保证 WebView2 子进程/UDF 文件锁释放
                ui.webview = None;
                ui.context = None;
                ui.strip = None;
                ui._strip_context = None;
                logger::log("退出（exit_requested）");
            }
            *control_flow = ControlFlow::Exit;
            return;
        }

        // 托盘/菜单事件轮询（tray-icon 全局 receiver；200ms 内响应）
        while let Ok(ev) = TrayIconEvent::receiver().try_recv() {
            if let TrayIconEvent::Click {
                button: MouseButton::Left,
                button_state: MouseButtonState::Up,
                ..
            } = ev
            {
                toggle_window(&mut ui);
            }
        }
        loop {
            let Ok(ev) = MenuEvent::receiver().try_recv() else {
                break;
            };
            let id = ev.id;
            if id == ui.ids.toggle {
                toggle_window(&mut ui);
            } else if id == ui.ids.reload {
                reload_page(&mut ui);
            } else if id == ui.ids.rebuild {
                rebuild_webview(&mut ui);
            } else if id == ui.ids.top {
                let v = ui.mi_top.as_ref().map(|m| m.is_checked()).unwrap_or(!ui.cfg.topmost);
                ui.cfg.topmost = v;
                ui.window.set_always_on_top(v);
                ui.cfg.save();
                logger::log(format!("窗口置顶: {}", v));
            } else if id == ui.ids.auto {
                let v = ui.mi_auto.as_ref().map(|m| m.is_checked()).unwrap_or(false);
                toggle_autostart(&mut ui, v);
            } else if id == ui.ids.clear {
                clear_cache_and_restart(&mut ui, control_flow);
                return;
            } else if id == ui.ids.logs {
                win32x::open_path(&ui.cfg.data_dir.join("logs"));
            } else if id == ui.ids.edit {
                win32x::open_path(&ui.cfg.ini_path);
            } else if id == ui.ids.exit {
                save_position(&mut ui);
                ui.webview = None;
                ui.context = None;
                ui.strip = None;
                ui._strip_context = None;
                logger::log("退出（托盘菜单）");
                *control_flow = ControlFlow::Exit;
                return;
            }
        }

        tick(&mut ui);
    });
}

fn initial_logical_size(event_loop: &tao::event_loop::EventLoop<UserEvent>, cfg: &Config) -> (f64, f64) {
    let (_, _, work_w, work_h) = win32x::primary_work_area();
    let scale = event_loop
        .primary_monitor()
        .map(|m| m.scale_factor())
        .unwrap_or(1.0);
    let max_w = (work_w as f64 / scale - 20.0).max(320.0);
    let max_h = (work_h as f64 / scale - 80.0).max(420.0);
    let (mut w, mut h) = cfg.size.unwrap_or((WINDOW_W as u32, WINDOW_H as u32));
    w = (w as f64).min(max_w).max(320.0) as u32;
    h = (h as f64).min(max_h).max(420.0) as u32;
    (w as f64, h as f64)
}

fn clamp_window(window: &Window) {
    if let (Some(mon), Ok(pos)) = (window.current_monitor(), window.outer_position()) {
        let mp = mon.position();
        let ms = mon.size();
        let size = window.outer_size();
        let max_x = (mp.x + ms.width as i32 - size.width as i32).max(mp.x);
        let max_y = (mp.y + ms.height as i32 - size.height as i32).max(mp.y);
        let nx = pos.x.clamp(mp.x, max_x);
        let ny = pos.y.clamp(mp.y, max_y);
        if nx != pos.x || ny != pos.y {
            window.set_outer_position(PhysicalPosition::new(nx, ny));
        }
    }
}

fn build_menu(topmost: bool, autostart: bool) -> (MenuItem, MenuItem, MenuItem, CheckMenuItem, CheckMenuItem, MenuItem, MenuItem, MenuItem, MenuItem) {
    let mi_toggle = MenuItem::new("显示 / 隐藏", true, None);
    let mi_reload = MenuItem::new("重新加载页面", true, None);
    let mi_rebuild = MenuItem::new("重建 WebView（渲染恢复）", true, None);
    let mi_top = CheckMenuItem::new("窗口置顶", true, topmost, None);
    let mi_auto = CheckMenuItem::new("开机自启（写入 HKCU Run）", true, autostart, None);
    let mi_clear = MenuItem::new("清除缓存并重启", true, None);
    let mi_logs = MenuItem::new("打开日志目录", true, None);
    let mi_edit = MenuItem::new("编辑配置 (rcdesk.ini)", true, None);
    let mi_exit = MenuItem::new("退出", true, None);
    (mi_toggle, mi_reload, mi_rebuild, mi_top, mi_auto, mi_clear, mi_logs, mi_edit, mi_exit)
}

fn build_webview(
    window: &Window,
    context: &mut WebContext,
    url: &str,
    proxy: EventLoopProxy<UserEvent>,
    bounds: Rect,
) -> Result<WebView, String> {
    let p_ipc = proxy.clone();
    let p_load = proxy;
    WebViewBuilder::new_with_web_context(context)
        .with_url(url)
        .with_bounds(bounds)
        .with_background_color((19, 17, 16, 255))
        // LNA 逃生阀（互审 P2-7）。注意：不要加 --enable-logging——它会拉起
        // msedgewebview2 的黑色控制台窗口，破坏绿色常驻形态；排障以 rcdesk.log 为准。
        .with_additional_browser_args("--disable-features=LocalNetworkAccessChecks")
        .with_initialization_script(INIT_SCRIPT)
        .with_ipc_handler(move |req: wry::http::Request<String>| {
            let _ = p_ipc.send_event(UserEvent::Ipc(req.body().clone()));
        })
        .with_on_page_load_handler(move |event, url| match event {
            PageLoadEvent::Started => {
                let _ = p_load.send_event(UserEvent::PageStarted(url));
            }
            PageLoadEvent::Finished => {
                let _ = p_load.send_event(UserEvent::PageFinished(url));
            }
        })
        .build_as_child(window)
        .map_err(|e| e.to_string())
}

fn build_strip(
    window: &Window,
    context: &mut WebContext,
    proxy: EventLoopProxy<UserEvent>,
    bounds: Rect,
) -> Result<WebView, String> {
    let p_ipc = proxy;
    WebViewBuilder::new_with_web_context(context)
        .with_html(STRIP_HTML)
        .with_bounds(bounds)
        .with_focused(false)
        .with_background_color((15, 13, 11, 255))
        .with_ipc_handler(move |req: wry::http::Request<String>| {
            let _ = p_ipc.send_event(UserEvent::Ipc(req.body().clone()));
        })
        .build_as_child(window)
        .map_err(|e| e.to_string())
}

/// 主内容区从顶部 28px 标题条之下开始；页面内部布局完全不动。
fn chrome_bounds(window: &Window) -> (Rect, Rect) {
    let size = window.inner_size();
    let scale = window.scale_factor();
    let bar = (STRIP_H * scale).round() as u32;
    let main = Rect {
        position: WryPos::new(0, bar as i32).into(),
        size: WrySize::new(size.width, size.height.saturating_sub(bar)).into(),
    };
    let strip = Rect {
        position: WryPos::new(0, 0).into(),
        size: WrySize::new(size.width, bar).into(),
    };
    (main, strip)
}

fn main_bounds(window: &Window, has_strip: bool) -> Rect {
    if has_strip {
        chrome_bounds(window).0
    } else {
        let s = window.inner_size();
        Rect {
            position: WryPos::new(0, 0).into(),
            size: WrySize::new(s.width, s.height).into(),
        }
    }
}

fn apply_bounds(ui: &Ui) {
    let main = main_bounds(&ui.window, ui.strip.is_some());
    let strip = chrome_bounds(&ui.window).1;
    if let Some(wv) = &ui.webview {
        let _ = wv.set_bounds(main);
    }
    if let Some(sv) = &ui.strip {
        let _ = sv.set_bounds(strip);
    }
}

fn toggle_window(ui: &mut Ui) {
    if ui.hidden || ui.window.is_minimized() {
        show_window(ui);
    } else {
        hide_window(ui);
    }
}

fn show_window(ui: &mut Ui) {    ui.pending_wv_hide = None;
    // 最小化态必须先 SW_RESTORE，单 set_visible 不会还原
    ui.window.set_visible(true);
    ui.window.set_minimized(false);
    ui.window.set_always_on_top(ui.cfg.topmost);
    if let Some(sv) = &ui.strip {
        let _ = sv.set_visible(true);
    }
    if let Some(wv) = &ui.webview {
        let _ = wv.set_visible(true);
        // 显式通知页面恢复轮询/SSE（WebView2 不会自动翻转 document.hidden）
        match wv.evaluate_script(
            "window.__rcdeskHostHidden=false; window.__rcdeskSetHidden && window.__rcdeskSetHidden(false)",
        ) {
            Ok(_) => logger::log("可见性钩子已发送: visible"),
            Err(e) => logger::log(format!("可见性钩子发送失败(visible): {}", e)),
        }
        let _ = wv.focus();
    }
    ui.window.set_focus();
    ui.hidden = false;
    ui.last_hb = Instant::now(); // 恢复可见给心跳一个宽限窗
    ui.was_minimized = false;
    logger::log("窗口显示（页面可见性钩子 → SSE 重连）");
}

fn hide_window(ui: &mut Ui) {
    // 关键顺序：先让页面断 SSE，再隐藏 WebView——SetIsVisible(false) 会挂起渲染，
    // 之后再 evaluate_script 可能根本不执行（2026-11-19 实测）。
    if let Some(wv) = &ui.webview {
        match wv.evaluate_script(
            "window.__rcdeskHostHidden=true; window.__rcdeskSetHidden && window.__rcdeskSetHidden(true)",
        ) {
            Ok(_) => logger::log("可见性钩子已发送: hidden"),
            Err(e) => logger::log(format!("可见性钩子发送失败(hidden): {}", e)),
        }
    }
    ui.window.set_visible(false);
    if let Some(sv) = &ui.strip {
        let _ = sv.set_visible(false);
    }
    ui.hidden = true;
    // WebView 的可见性延后 150ms 落，给页面脚本执行留时间
    ui.pending_wv_hide = Some(Instant::now());
    save_position(ui);
    logger::log("窗口隐藏到托盘（页面可见性钩子 → SSE 断开）");
}

fn reload_page(ui: &mut Ui) {
    ui.ready = false;
    ui.mode = Mode::Normal;
    ui.retries = 0;
    ui.load_start = Instant::now();
    ui.last_hb = Instant::now();
    if let Some(wv) = &ui.webview {
        let _ = wv.load_url(&ui.cfg.url);
        logger::log("重新加载页面");
    } else {
        // WebView 已不存在（重建失败/渲染崩溃）→ 手动重试必须绕过重建冷却
        ui.last_rebuild = Instant::now() - REBUILD_GUARD;
        rebuild_webview(ui);
    }
}

fn rebuild_webview(ui: &mut Ui) {
    if ui.last_rebuild.elapsed() < REBUILD_GUARD {
        logger::log("重建 WebView 冷却中，忽略");
        return;
    }
    logger::log("重建 WebView");
    ui.webview = None; // drop 旧 WebView
    ui.ready = false;
    ui.mode = Mode::Normal;
    ui.retries = 0;
    ui.load_start = Instant::now();
    ui.last_hb = Instant::now();
    ui.last_rebuild = Instant::now();
    let build = {
        let Some(ctx) = ui.context.as_mut() else {
            logger::log("WebContext 不存在，无法重建");
            return;
        };
        build_webview(
            &ui.window,
            ctx,
            &ui.cfg.url,
            ui.proxy.clone(),
            main_bounds(&ui.window, ui.strip.is_some()),
        )
    };
    match build {
        Ok(wv) => {
            let _ = wv.set_visible(!ui.hidden);
            let _ = wv.focus();
            ui.webview = Some(wv);
        }
        Err(e) => {
            logger::log(format!("WebView 重建失败: {}", e));
            win32x::message_box("WebView2 重建失败，请检查 WebView2 Runtime。", APP_TITLE);
            win32x::open_url(&ui.cfg.url);
        }
    }
}

fn handle_ipc(ui: &mut Ui, msg: &str) {
    match msg {
        "win:drag" => {
            let _ = ui.window.drag_window();
        }
        "win:min" => {
            ui.window.set_minimized(true);
            logger::log("窗口最小化（自绘标题条）");
        }
        "win:close" => {
            logger::log("标题条关闭请求");
            if ui.has_tray {
                hide_window(ui);
            } else {
                ui.exit_requested = true;
            }
        }
        "ready" => {
            if ui.mode == Mode::Normal {
                if !ui.ready {
                    logger::log("页面就绪（rc-app 标记）");
                }
                ui.ready = true;
                ui.retries = 0;
            }
        }
        "retry" => reload_page(ui),
        "clearcache" => {
            let _ = std::fs::write(ui.cfg.clear_cache_marker(), b"1");
            logger::log("页面请求清除缓存并重启");
            win32x::restart_after_delay(&ui.exe);
            ui.exit_requested = true;
        }
        "exit" => {
            logger::log("页面请求退出");
            save_position(ui);
            ui.exit_requested = true;
        }
        "hb" => {
            ui.last_hb = Instant::now();
        }
        m if m.starts_with("vis:") => {
            logger::log(format!("页面可见性回调: {}", m));
        }
        m if m.starts_with("es:") => {
            logger::log(format!("页面 SSE 状态: {}", &m[3..]));
        }
        m if m.starts_with("es-fallback:") => {
            logger::log(format!("EventSource 兜底关闭: {}", &m[12..]));
        }
        other => {
            logger::log(format!("未知 IPC: {}", other));
        }
    }
}

fn toggle_autostart(ui: &mut Ui, v: bool) {
    if win32x::on_removable_media(&ui.exe) {
        win32x::message_box("程序位于可移动/网络介质，已禁用开机自启。", APP_TITLE);
        if let Some(m) = &ui.mi_auto {
            m.set_checked(false);
        }
        let _ = win32x::autostart_set(false, &ui.exe);
        return;
    }
    let ok = win32x::autostart_set(v, &ui.exe);
    if !ok {
        win32x::message_box(
            "开机自启写入失败（HKCU Run 不可写）。请检查系统安全软件或注册表权限。",
            APP_TITLE,
        );
        logger::log("开机自启写入失败");
    }
    if let Some(m) = &ui.mi_auto {
        m.set_checked(if ok { v } else { win32x::autostart_enabled() });
    }
    logger::log(format!("开机自启: {} ({})", v, if ok { "ok" } else { "失败" }));
}

fn clear_cache_and_restart(ui: &mut Ui, control_flow: &mut ControlFlow) {
    let _ = std::fs::write(ui.cfg.clear_cache_marker(), b"1");
    logger::log("清除缓存并重启");
    save_position(ui);
    win32x::restart_after_delay(&ui.exe);
    // 先释放 WebView/UDF 文件锁，新进程启动时才能删掉 rcdesk-data
    ui.webview = None;
    ui.context = None;
    ui.strip = None;
    ui._strip_context = None;
    *control_flow = ControlFlow::Exit;
}

fn save_position(ui: &mut Ui) {
    // 最小化时 GetWindowRect 是 -32000/199x34，写进 ini 会污染下次启动
    if ui.window.is_minimized() {
        return;
    }
    if let Ok(p) = ui.window.outer_position() {
        ui.cfg.pos = Some((p.x, p.y));
    }
    let s = ui.window.inner_size();
    let sf = ui.window.scale_factor();
    if s.width > 0 && s.height > 0 {
        ui.cfg.size = Some(((s.width as f64 / sf) as u32, (s.height as f64 / sf) as u32));
    }
    ui.cfg.save();
    ui.dirty = false;
    ui.last_save = Instant::now();
}

fn tick(ui: &mut Ui) {
    // 二次启动唤出：对方进程直接 ShowWindow 了我们的 HWND，本进程状态还是 hidden，
    // 这里检测到“窗口已可见”就补走完整显示流程（含页面可见性钩子/重连 SSE）。
    if ui.hidden && ui.window.is_visible() {
        logger::log("检测到窗口被外部唤出（二次启动），补全显示流程");
        show_window(ui);
    }

    // 最小化期间 WebView2 会节流定时器；还原后给心跳一个宽限窗，避免首拍误重建
    let minimized = ui.window.is_minimized();
    if ui.was_minimized && !minimized && !ui.hidden {
        ui.last_hb = Instant::now();
    }
    ui.was_minimized = minimized;

    // 隐藏时 WebView 的不可见延后落地（先让页面钩子执行完）
    if let Some(t) = ui.pending_wv_hide {
        if t.elapsed() >= Duration::from_millis(150) {
            if let Some(wv) = &ui.webview {
                let _ = wv.set_visible(false);
            }
            ui.pending_wv_hide = None;
        }
    }

    // 首屏看门狗：12s 未就绪自动重试 2 次 → 错误面板（互审 P0-3）
    if ui.mode == Mode::Normal && !ui.ready && ui.load_start.elapsed() >= WATCHDOG {
        if ui.retries < RETRY_MAX {
            ui.retries += 1;
            logger::log(format!(
                "页面 {}s 未就绪，自动重试 {}/{}",
                WATCHDOG.as_secs(),
                ui.retries,
                RETRY_MAX
            ));
            if let Some(wv) = &ui.webview {
                let _ = wv.load_url(&ui.cfg.url);
            }
            ui.load_start = Instant::now();
        } else {
            show_error_page(ui, "页面加载超时：12s 内未检测到应用页面就绪标记。");
        }
    }

    // 渲染进程崩溃兜底：页面每 3s IPC 心跳，可见态 12s 无心跳视为渲染死（互审 P0-3）
    if ui.mode == Mode::Normal
        && ui.ready
        && !ui.hidden
        && !minimized
        && ui.last_hb.elapsed() > HB_TIMEOUT
        && ui.last_rebuild.elapsed() > REBUILD_GUARD
    {
        logger::log(format!(
            "页面心跳丢失 {}s，判定渲染进程异常，自动重建",
            HB_TIMEOUT.as_secs()
        ));
        rebuild_webview(ui);
    }

    if ui.dirty && ui.last_save.elapsed() > Duration::from_secs(2) {
        save_position(ui);
    }
}

fn show_error_page(ui: &mut Ui, msg: &str) {
    ui.mode = Mode::Error;
    ui.ready = false;
    logger::log(format!("显示错误面板: {}", msg));
    let html = error_html(&ui.cfg.url, msg);
    if let Some(wv) = &ui.webview {
        let _ = wv.load_url(&data_url(&html));
    }
}

fn error_html(url: &str, msg: &str) -> String {
    let url = escape_html(url);
    let msg = escape_html(msg);
    format!(
        r#"<!doctype html><html lang="zh-CN"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>MyRadio 遥控 · 加载失败</title>
<style>
html,body{{height:100%;margin:0;background:#131110;color:#e8ddc8;
font:15px/1.65 "Microsoft YaHei","PingFang SC",sans-serif}}
.box{{max-width:360px;margin:0 auto;padding:56px 24px}}
h1{{font-size:18px;color:#d8a94e;margin:0 0 14px}}
p{{margin:0 0 14px;color:#b9ae9a;word-break:break-all}}
.u{{color:#8f8574;font-size:12px}}
button{{display:block;width:100%;margin:10px 0;padding:11px 14px;border-radius:8px;
border:1px solid #4a4034;background:#211d18;color:#e8ddc8;font-size:15px}}
button.pri{{background:#d8a94e;border-color:#d8a94e;color:#1a1510;font-weight:600}}
</style></head><body><div class="box">
<h1>控制页面加载失败</h1>
<p>{}</p>
<p class="u">页面地址：{}</p>
<button class="pri" onclick="window.ipc.postMessage('retry')">重试</button>
<button onclick="window.ipc.postMessage('clearcache')">清除缓存并重启</button>
<button onclick="window.ipc.postMessage('exit')">退出程序</button>
<p class="u">也可以右键托盘图标 →「重新加载页面」。<br>
若设备可用但页面全失败，请确认页面源与设备 OTA base_url 同源（设备白名单）。</p>
</div></body></html>"#,
        msg, url
    )
}

fn escape_html(s: &str) -> String {
    s.replace('&', "&amp;")
        .replace('<', "&lt;")
        .replace('>', "&gt;")
        .replace('"', "&quot;")
}

fn data_url(html: &str) -> String {
    let mut out = String::with_capacity(html.len() * 3 + 32);
    out.push_str("data:text/html;charset=utf-8,");
    for b in html.bytes() {
        match b {
            b'A'..=b'Z' | b'a'..=b'z' | b'0'..=b'9' | b'-' | b'_' | b'.' | b'~' | b' ' => {
                out.push(b as char)
            }
            _ => out.push_str(&format!("%{:02X}", b)),
        }
    }
    out
}

const STRIP_HTML: &str = r#"<!doctype html><html><head><meta charset="utf-8">
<style>
html,body{margin:0;height:100%;overflow:hidden;background:#0f0d0b;
font-family:"Microsoft YaHei",system-ui,sans-serif;user-select:none;-webkit-user-select:none}
#bar{height:28px;display:flex;align-items:center;background:#0f0d0b;
border-bottom:1px solid #2a2520;padding-right:4px;box-sizing:border-box}
#drag{flex:1;height:100%}
button{width:38px;height:28px;border:0;background:transparent;color:#b9ae9a;
font:15px/1 "Segoe UI",Arial,sans-serif;cursor:pointer;padding:0}
button:hover{background:#26221c;color:#e8ddc8}
#close:hover{background:#b03a2e;color:#fff}
</style></head><body><div id="bar"><div id="drag"></div>
<button id="min" title="最小化">&#x2014;</button>
<button id="close" title="关闭到托盘">&#xD7;</button></div>
<script>
(function () {
  function post(m) { try { window.ipc.postMessage(m); } catch (e) {} }
  document.getElementById('drag').addEventListener('pointerdown', function (e) {
    if (e.button === 0) { e.preventDefault(); post('win:drag'); }
  });
  document.getElementById('min').addEventListener('click', function () { post('win:min'); });
  document.getElementById('close').addEventListener('click', function () { post('win:close'); });
})();
</script></body></html>"#;

const INIT_SCRIPT: &str = r#"
(function () {
  /* EventSource 兜底（NAS 旧版页面没有 __rcdeskSetHidden 时）：
   * 包裹构造函数记录所有实例，宿主隐藏时直接 close，保证设备唯一事件流槽释放；
   * 显示后旧页面自身的 5s 保活巡检会重建 SSE。 */
  try {
    if (!window.__rcdeskESPatch && typeof EventSource !== "undefined") {
      window.__rcdeskESPatch = true;
      window.__rcdeskHostHidden = false;
      var OrigES = window.EventSource;
      var list = [];
      /* 页面 g_es.close() 后从 list 移除：新版页面有自己的 __rcdeskSetHidden，
       * 不会走兜底 hide 清表，否则长期托盘运行会缓慢累积已关闭实例 */
      var origClose = OrigES.prototype.close;
      OrigES.prototype.close = function () {
        try { origClose.call(this); } catch (e) {}
        var i = list.indexOf(this);
        if (i >= 0) list.splice(i, 1);
      };
      var FakeES = function () { this.readyState = 2; this.onmessage = null; this.onopen = null; this.onerror = null; };
      FakeES.prototype.close = function () {};
      FakeES.prototype.addEventListener = function () {};
      var WrappedES = function (u, c) {
        /* 宿主隐藏期间旧版页面的 5s 保活会反复重连：直接给假实例（不建连接） */
        if (window.__rcdeskHostHidden) return new FakeES();
        var es = new OrigES(u, c);
        list.push(es);
        return es;
      };
      WrappedES.prototype = OrigES.prototype;
      window.EventSource = WrappedES;
      if (typeof window.__rcdeskSetHidden !== "function") {
        window.__rcdeskSetHidden = function (h) {
          window.__rcdeskHostHidden = !!h;
          if (h) {
            var arr = list.slice();
            list.length = 0;
            for (var i = 0; i < arr.length; i++) {
              try { arr[i].close(); } catch (e) {}
            }
          }
          try { if (window.ipc) window.ipc.postMessage("es-fallback:" + (h ? 1 : 0)); } catch (e) {}
        };
      }
    }
  } catch (e) {}

  function ready() {
    try {
      if (document.body && document.body.classList &&
          document.body.classList.contains('rc-app')) {
        window.ipc.postMessage('ready');
        return true;
      }
    } catch (e) {}
    return false;
  }
  if (ready()) return;
  document.addEventListener('DOMContentLoaded', function () {
    if (ready()) return;
    try {
      var mo = new MutationObserver(function () {
        if (ready()) mo.disconnect();
      });
      mo.observe(document.documentElement || document, {
        subtree: true, attributes: true, attributeFilter: ['class']
      });
    } catch (e) {}
  });
  /* 渲染进程存活心跳：Rust 侧 12s 无心跳自动重建 WebView */
  setInterval(function () {
    try { window.ipc.postMessage('hb'); } catch (e) {}
  }, 3000);
})();
"#;
