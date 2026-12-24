use std::fs::{self, OpenOptions};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::sync::Mutex;

static LOG_PATH: Mutex<Option<PathBuf>> = Mutex::new(None);

pub fn init(dir: &Path) {
    let _ = fs::create_dir_all(dir);
    let path = dir.join("rcdesk.log");
    if let Ok(mut guard) = LOG_PATH.lock() {
        *guard = Some(path);
    }
}

/// 项目纪律“报障先取证”：桌面端同样要落盘日志（互审 P1-6）
pub fn log(msg: impl AsRef<str>) {
    let Ok(guard) = LOG_PATH.lock() else {
        return;
    };
    let Some(path) = guard.as_ref() else {
        return;
    };
    // 1MB 轮转，最多保留一份 .old（Windows rename 不覆盖已存在文件）
    if let Ok(meta) = fs::metadata(path) {
        if meta.len() > 1_000_000 {
            let old = path.with_extension("log.old");
            let _ = fs::remove_file(&old);
            let _ = fs::rename(path, &old);
        }
    }
    // 目录被清缓存删掉时，log 不静默丢失：兜底重建父目录
    let open = OpenOptions::new().create(true).append(true).open(path);
    let open = match open {
        Ok(f) => Ok(f),
        Err(_) => {
            if let Some(parent) = path.parent() {
                let _ = fs::create_dir_all(parent);
            }
            OpenOptions::new().create(true).append(true).open(path)
        }
    };
    if let Ok(mut f) = open {
        let _ = writeln!(f, "[{}] {}", timestamp(), msg.as_ref());
    }
}

fn timestamp() -> String {
    use std::time::{SystemTime, UNIX_EPOCH};
    let secs = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_secs())
        .unwrap_or(0);
    format!(
        "{:02}:{:02}:{:02}Z",
        (secs / 3600) % 24,
        (secs / 60) % 60,
        secs % 60
    )
}
