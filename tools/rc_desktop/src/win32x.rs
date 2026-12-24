//! Windows 平台小工具：单实例、开机自启（HKCU Run）、系统对话框/外壳打开、可移动介质判断。
//! 全部走 windows-sys，零额外依赖。

use std::ffi::c_void;
use std::path::Path;
use std::sync::atomic::{AtomicIsize, Ordering};
use std::sync::Mutex;

use windows_sys::core::BOOL;
use windows_sys::Win32::Foundation::{
    CloseHandle, GetLastError, ERROR_ALREADY_EXISTS, HANDLE, HWND, LPARAM, RECT,
};
use windows_sys::Win32::Storage::FileSystem::GetDriveTypeW;
use windows_sys::Win32::Graphics::Dwm::{
    DwmSetWindowAttribute, DWMWA_WINDOW_CORNER_PREFERENCE, DWMWCP_ROUND,
};
use windows_sys::Win32::System::WindowsProgramming::{DRIVE_REMOTE, DRIVE_REMOVABLE};
use windows_sys::Win32::System::Registry::{
    RegCloseKey, RegDeleteValueW, RegOpenKeyExW, RegQueryValueExW, RegSetValueExW, HKEY,
    HKEY_CURRENT_USER, KEY_QUERY_VALUE, KEY_SET_VALUE, REG_SZ,
};
use windows_sys::Win32::System::Threading::CreateMutexW;
use windows_sys::Win32::UI::Shell::ShellExecuteW;
use windows_sys::Win32::UI::WindowsAndMessaging::{
    EnumWindows, GetClassNameW, GetWindowRect, GetWindowTextLengthW, GetWindowTextW, IsIconic,
    MessageBoxW, SetForegroundWindow, ShowWindow, SystemParametersInfoW, MB_ICONWARNING, MB_OK,
    SPI_GETWORKAREA, SW_RESTORE, SW_SHOW,
};

const RUN_KEY: &str = "Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const RUN_VALUE: &str = "MyRadioRcDesk";

pub fn wide(s: &str) -> Vec<u16> {
    s.encode_utf16().chain(std::iter::once(0)).collect()
}

/// Windows 11 DWM 圆角（Win10 调用失败则保持直角，无副作用）
pub fn round_corners(hwnd: isize) {
    let pref: i32 = DWMWCP_ROUND;
    unsafe {
        DwmSetWindowAttribute(
            hwnd as HWND,
            DWMWA_WINDOW_CORNER_PREFERENCE as u32,
            &pref as *const i32 as *const c_void,
            std::mem::size_of::<i32>() as u32,
        );
    }
}

/// Some(handle)=首个实例（句柄须持有到进程结束）；None=已有实例在跑
pub fn acquire_single_instance() -> Option<HANDLE> {
    let name = wide("Local\\MyRadioRcDesk_SingleInstance");
    let h = unsafe { CreateMutexW(std::ptr::null(), 0, name.as_ptr()) };
    if h.is_null() {
        // 创建失败不阻止启动（宁可双开也不要打不开）
        return Some(h);
    }
    if unsafe { GetLastError() } == ERROR_ALREADY_EXISTS {
        unsafe { CloseHandle(h) };
        None
    } else {
        Some(h)
    }
}

/// 二次启动：把已有实例的窗口唤到前台。
/// 不能用裸 FindWindowW——同标题的隐藏小窗口（其它程序/qt 标题栏）会抢匹配；
/// 这里枚举顶层窗口，要求标题精确、可见、宽度 ≥300。
static FIND_TITLE: Mutex<Option<String>> = Mutex::new(None);
static FOUND_HWND: AtomicIsize = AtomicIsize::new(0);

unsafe extern "system" fn enum_find(hwnd: HWND, _lparam: LPARAM) -> BOOL {
    // 注意不能要求 IsWindowVisible：窗口隐藏到托盘后正是要被唤出的对象
    let len = GetWindowTextLengthW(hwnd);
    if len <= 0 {
        return 1;
    }
    let mut buf = vec![0u16; (len + 1) as usize];
    GetWindowTextW(hwnd, buf.as_mut_ptr(), len + 1);
    let title = String::from_utf16_lossy(&buf[..len as usize]);
    let want = FIND_TITLE
        .lock()
        .ok()
        .and_then(|g| g.clone())
        .unwrap_or_default();
    if title != want {
        return 1;
    }
    // tao 的主窗口类名固定为 "Window Class"，再加一层防同名误匹配
    let mut cls = [0u16; 64];
    let n = GetClassNameW(hwnd, cls.as_mut_ptr(), cls.len() as i32);
    if n <= 0 || String::from_utf16_lossy(&cls[..n as usize]) != "Window Class" {
        return 1;
    }
    let mut r = RECT {
        left: 0,
        top: 0,
        right: 0,
        bottom: 0,
    };
    GetWindowRect(hwnd, &mut r);
    // 最小化窗口的 rect 是 199x34（屏幕外 -32000），不能按宽度过滤
    if r.right - r.left < 300 && IsIconic(hwnd) == 0 {
        return 1;
    }
    FOUND_HWND.store(hwnd as isize, Ordering::SeqCst);
    0 // 停止枚举
}

pub fn activate_existing(title: &str) -> bool {
    if let Ok(mut g) = FIND_TITLE.lock() {
        *g = Some(title.to_string());
    }
    for _ in 0..30 {
        FOUND_HWND.store(0, Ordering::SeqCst);
        unsafe {
            EnumWindows(Some(enum_find), 0);
        }
        let h = FOUND_HWND.load(Ordering::SeqCst);
        if h != 0 {
            let hwnd = h as HWND;
            unsafe {
                ShowWindow(hwnd, SW_RESTORE);
                ShowWindow(hwnd, SW_SHOW);
                SetForegroundWindow(hwnd);
            }
            return true;
        }
        std::thread::sleep(std::time::Duration::from_millis(100));
    }
    false
}

pub fn autostart_enabled() -> bool {
    autostart_command().is_some()
}

pub fn autostart_command() -> Option<String> {
    let key = wide(RUN_KEY);
    let mut hkey: HKEY = std::ptr::null_mut();
    let rc = unsafe { RegOpenKeyExW(HKEY_CURRENT_USER, key.as_ptr(), 0, KEY_QUERY_VALUE, &mut hkey) };
    if rc != 0 {
        return None;
    }
    let name = wide(RUN_VALUE);
    let mut ty = 0u32;
    let mut size = 0u32;
    let rc = unsafe {
        RegQueryValueExW(
            hkey,
            name.as_ptr(),
            std::ptr::null(),
            &mut ty,
            std::ptr::null_mut(),
            &mut size,
        )
    };
    if rc != 0 || size == 0 {
        unsafe { RegCloseKey(hkey) };
        return None;
    }
    let mut buf = vec![0u16; (size as usize) / 2 + 1];
    let mut size2 = size;
    let rc = unsafe {
        RegQueryValueExW(
            hkey,
            name.as_ptr(),
            std::ptr::null(),
            &mut ty,
            buf.as_mut_ptr() as *mut u8,
            &mut size2,
        )
    };
    unsafe { RegCloseKey(hkey) };
    if rc != 0 {
        return None;
    }
    let mut len = (size2 as usize) / 2;
    while len > 0 && buf[len - 1] == 0 {
        len -= 1;
    }
    Some(String::from_utf16_lossy(&buf[..len]))
}

pub fn autostart_set(enabled: bool, exe: &Path) -> bool {
    let key = wide(RUN_KEY);
    let mut hkey: HKEY = std::ptr::null_mut();
    let rc = unsafe { RegOpenKeyExW(HKEY_CURRENT_USER, key.as_ptr(), 0, KEY_SET_VALUE, &mut hkey) };
    if rc != 0 {
        return false;
    }
    let name = wide(RUN_VALUE);
    let ok = if enabled {
        let cmd = format!("\"{}\" --tray", exe.display());
        let data: Vec<u16> = cmd.encode_utf16().collect();
        unsafe {
            RegSetValueExW(
                hkey,
                name.as_ptr(),
                0,
                REG_SZ,
                data.as_ptr() as *const u8,
                (data.len() * 2) as u32,
            ) == 0
        }
    } else {
        let rc2 = unsafe { RegDeleteValueW(hkey, name.as_ptr()) };
        rc2 == 0 || rc2 == 2 // 2 = ERROR_FILE_NOT_FOUND（本来就没有）
    };
    unsafe { RegCloseKey(hkey) };
    ok
}

pub fn open_path(path: &Path) {
    let op = wide("open");
    let file = wide(&path.display().to_string());
    unsafe {
        ShellExecuteW(
            std::ptr::null_mut(),
            op.as_ptr(),
            file.as_ptr(),
            std::ptr::null(),
            std::ptr::null(),
            1,
        );
    }
}

pub fn open_url(url: &str) {
    let op = wide("open");
    let file = wide(url);
    unsafe {
        ShellExecuteW(
            std::ptr::null_mut(),
            op.as_ptr(),
            file.as_ptr(),
            std::ptr::null(),
            std::ptr::null(),
            1,
        );
    }
}

pub fn message_box(text: &str, caption: &str) {
    let t = wide(text);
    let c = wide(caption);
    unsafe {
        MessageBoxW(
            std::ptr::null_mut(),
            t.as_ptr(),
            c.as_ptr(),
            MB_OK | MB_ICONWARNING,
        );
    }
}

/// 网络路径（UNC / 映射网络盘）：WebView2 UDF 不支持，必须回退本地。
/// 注意与 on_removable_media 区分：可写 U 盘允许“随盘绿色”，不在此列。
pub fn on_network_path(path: &Path) -> bool {
    let s = path.to_string_lossy();
    if s.starts_with("\\\\") {
        return true;
    }
    let Some(drive) = s.chars().next() else {
        return false;
    };
    if !drive.is_ascii_alphabetic() {
        return false;
    }
    let root = wide(&format!("{}:\\", drive));
    unsafe { GetDriveTypeW(root.as_ptr()) == DRIVE_REMOTE }
}

/// 可移动/网络介质上禁用开机自启（互审 P1-7）
pub fn on_removable_media(exe: &Path) -> bool {
    let s = exe.to_string_lossy();
    if s.starts_with("\\\\") {
        return true; // UNC
    }
    let Some(drive) = s.chars().next() else {
        return false;
    };
    if !drive.is_ascii_alphabetic() {
        return false;
    }
    let root = wide(&format!("{}:\\", drive));
    let t = unsafe { GetDriveTypeW(root.as_ptr()) };
    t == DRIVE_REMOVABLE || t == DRIVE_REMOTE
}

/// 主显示器工作区（物理像素），用于首窗尺寸/位置兜底钳制
pub fn primary_work_area() -> (i32, i32, u32, u32) {
    let mut r = RECT {
        left: 0,
        top: 0,
        right: 0,
        bottom: 0,
    };
    unsafe {
        SystemParametersInfoW(
            SPI_GETWORKAREA,
            0,
            &mut r as *mut RECT as *mut c_void,
            0,
        );
    }
    if r.right <= r.left || r.bottom <= r.top {
        return (0, 0, 1920, 1080);
    }
    (r.left, r.top, (r.right - r.left) as u32, (r.bottom - r.top) as u32)
}

/// 清缓存：旧进程退出后延迟启动新进程（新进程启动时删 UDF 目录）
pub fn restart_after_delay(exe: &Path) {
    use std::os::windows::process::CommandExt;
    const CREATE_NO_WINDOW: u32 = 0x0800_0000;
    let cmd = format!("ping -n 3 127.0.0.1 >NUL & start \"\" \"{}\"", exe.display());
    let _ = std::process::Command::new("cmd")
        .args(["/C", &cmd])
        .creation_flags(CREATE_NO_WINDOW)
        .spawn();
}
