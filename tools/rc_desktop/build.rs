fn main() {
    #[cfg(target_os = "windows")]
    {
        let version = std::env::var("CARGO_PKG_VERSION").unwrap_or_else(|_| "1.1.0".to_string());
        let mut res = winresource::WindowsResource::new();
        res.set_icon("assets/icon.ico");
        res.set("ProductName", "MyRadio RcDesk");
        res.set("FileDescription", "MyRadio 遥控桌面托盘程序");
        res.set("ProductVersion", &version);
        res.set("FileVersion", &version);
        res.set("LegalCopyright", "MyRadio");
        res.compile().expect("嵌入 Windows 图标/版本资源失败");
    }
}
