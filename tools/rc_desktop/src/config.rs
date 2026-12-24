use std::env;
use std::fs;
use std::path::{Path, PathBuf};

pub const APP_NAME: &str = "MyRadioRcDesk";
/// 与 APK 壳 HOME_URL 一致（省一次 302）；必须与设备 OTA base_url 同源，
/// 否则设备 rcOriginAllowed 精确匹配失败会全 403（方案 §4）。
pub const DEFAULT_URL: &str = "http://ieomkg.myds.me:20001/rc/index.html";

#[derive(Clone, Debug)]
pub struct Config {
    /// exe 同级（可写）或 %LOCALAPPDATA%\MyRadioRcDesk
    pub base_dir: PathBuf,
    pub data_dir: PathBuf,
    pub ini_path: PathBuf,
    pub url: String,
    pub topmost: bool,
    /// 物理坐标（跨显示器钳制用）
    pub pos: Option<(i32, i32)>,
    /// 逻辑尺寸
    pub size: Option<(u32, u32)>,
}

impl Config {
    pub fn load() -> Self {
        let exe_path = env::current_exe().ok();
        let exe_dir = exe_path
            .as_ref()
            .and_then(|p| p.parent().map(Path::to_path_buf))
            .unwrap_or_else(|| PathBuf::from("."));
        // 互审 P1-2：可写性用实际写探针判；网络盘/OneDrive 同步目录回退本地
        // （WebView2 UDF 不支持网络路径）。可写 U 盘保持随盘绿色，不强制回退。
        let network = exe_path
            .as_ref()
            .map(|p| crate::win32x::on_network_path(p))
            .unwrap_or(false);
        let in_onedrive = env::var_os("OneDrive")
            .map(PathBuf::from)
            .map(|d| exe_dir.starts_with(&d))
            .unwrap_or(false);
        let base_dir = if !network && !in_onedrive && dir_writable(&exe_dir) {
            exe_dir
        } else {
            let d = local_appdata().join(APP_NAME);
            let _ = fs::create_dir_all(&d);
            d
        };
        let data_dir = base_dir.join("rcdesk-data");
        let _ = fs::create_dir_all(&data_dir);
        let ini_path = base_dir.join("rcdesk.ini");
        let mut cfg = Config {
            base_dir,
            data_dir,
            ini_path,
            url: DEFAULT_URL.to_string(),
            topmost: false,
            pos: None,
            size: None,
        };
        cfg.load_ini();
        cfg
    }

    fn load_ini(&mut self) {
        let Ok(s) = fs::read_to_string(&self.ini_path) else {
            return;
        };
        let mut x = None;
        let mut y = None;
        let mut w = None;
        let mut h = None;
        for line in s.lines() {
            let line = line.trim();
            if line.is_empty() || line.starts_with('#') {
                continue;
            }
            let Some((k, v)) = line.split_once('=') else {
                continue;
            };
            let (k, v) = (k.trim(), v.trim());
            match k {
                "url" if !v.is_empty() => self.url = v.to_string(),
                "topmost" => self.topmost = v == "1" || v.eq_ignore_ascii_case("true"),
                "x" => x = v.parse::<i32>().ok(),
                "y" => y = v.parse::<i32>().ok(),
                "w" => w = v.parse::<u32>().ok(),
                "h" => h = v.parse::<u32>().ok(),
                _ => {}
            }
        }
        if let (Some(x), Some(y)) = (x, y) {
            self.pos = Some((x, y));
        }
        if let (Some(w), Some(h)) = (w, h) {
            if w >= 320 && h >= 400 {
                self.size = Some((w, h));
            }
        }
    }

    pub fn save(&self) {
        let mut s = String::new();
        s.push_str("# MyRadio RcDesk 配置（绿色程序；URL 必须与设备 OTA base_url 同源）\n");
        s.push_str(&format!("url={}\n", self.url));
        s.push_str(&format!("topmost={}\n", if self.topmost { 1 } else { 0 }));
        if let Some((x, y)) = self.pos {
            s.push_str(&format!("x={}\ny={}\n", x, y));
        }
        if let Some((w, h)) = self.size {
            s.push_str(&format!("w={}\nh={}\n", w, h));
        }
        let _ = fs::write(&self.ini_path, s);
    }

    pub fn clear_cache_marker(&self) -> PathBuf {
        self.base_dir.join(".clear_cache_on_start")
    }
}

fn dir_writable(dir: &Path) -> bool {
    let probe = dir.join(".rcdesk_write_test");
    match fs::write(&probe, b"x") {
        Ok(_) => {
            let _ = fs::remove_file(&probe);
            true
        }
        Err(_) => false,
    }
}

fn local_appdata() -> PathBuf {
    env::var_os("LOCALAPPDATA")
        .map(PathBuf::from)
        .unwrap_or_else(env::temp_dir)
}
