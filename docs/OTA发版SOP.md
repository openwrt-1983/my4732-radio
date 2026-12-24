# OTA 发版 SOP（v2.23.0 实战定稿 2026-10-04）

> 任一会话发版照此执行。渠道=**OTA 管理平台站点**（接手项目实现，见 docs/OTA管理平台方案.md
> v4 与记忆 ota-admin-platform-plan）；**旧静态链（nas_deploy.py）已废弃勿用**——v2.23.0 实测
> 静态目录被平台反代遮蔽，文件传上去设备看不见（白做）。

## 渠道拓扑
- 设备 → 公网 `http://ieomkg.myds.me:20001/my4732radio/...` → nginx 反代 → **平台**（内网 `http://192.168.30.100:20002`，NAS 群晖宿主 Node + sql.js）；
- manifest 由平台按"当前发布"动态出；bin 静态落 `web/<proj>/fw/` 同目录流式下载；
- 心跳 = 设备 GET `<base>/hb`（200 即活），统计走 nginx access_log。

## 发版五步（脚本一条龙）
1. **升版本**：`include/FwVersion.h` 三段+STRING 同改（**用 Edit 工具**——文件 CRLF，
   python heredoc 锚点会失配白跑；版本必须 **> 设备当前运行版本**，设备只升不降）；
2. **编译**：`env -u MSYSTEM ~/.platformio/penv/Scripts/pio.exe run`
   （**pio.exe 实际在 `C:\Users\ieomk\.platformio\penv\Scripts\`**；本行曾误写
   `C:/.platformio`（C 盘根，另一目录）致多次踩坑 2026-10-26。勿加
   `PLATFORMIO_CORE_DIR`——默认核目录已装好平台；另 GitHub 直连间歇重置，
   平台包重安装失败时重试即可（缓存键在，2MB 平台包小窗口能过）；
   **构建命令禁用 `| tail` 类管道收尾——管道吃退出码，编译失败会静默跑旧 bin**）；
3. **打包**：`python tools/release_fw.py`（防呆：版本未比上次发布递增即中止）；
4. **平台发布**（登录→上传→激活→公网验证全自动）：
   ```
   C:/.platformio/penv/Scripts/python.exe tools/ota_publish.py --user admin --password XXX
   ```
   密码向用户索取（**不入 git/不入 docs/不进提交信息**；对话暴露后提醒用户站点改密）；
   不带 --password 则交互 getpass。重复版本平台会 409 拒绝（防同版本重发盲区）——
   见到此错 = 升 FwVersion 后重来，不是脚本坏。
5. **提交**：`git commit` FwVersion.h（+建议 tag v<ver>）。

## 平台 API 速查（脚本已封装，直调时用）
- `POST /api/login` JSON `{username,password}` → `{csrf_token}` + session cookie；
- 写操作一律带 `X-CSRF-Token: <csrf_token>`；
- `POST /api/projects/<proj>/firmware` multipart：`version`（三段式，-rc1 设备不识别）、
  `notes`（必填）、`filename`、`firmware`（bin 首字节 0xE9，≤6.5MB）；
- `GET /api/projects/<proj>/firmware` 列表取 `id`；
- `POST /api/projects/<proj>/activate` JSON `{id}` = 设为当前（牵引版本）；
- 验证：公网 `GET /<proj>/fw/manifest.json` → version/sha256 与本地 release_fw 输出一致。

## 禁忌与坑（全部实战踩过）
- **nas_deploy.py 静态部署已废**——传了也是设备看不见的孤儿文件；
- **平台数据库严禁 SSH 直改**（内存库离线协议：内存副本下次 flush 覆盖=静默失效；
  维护必须"维护锁+停进程+离线子命令+启动验活"，见 ota-admin-platform-plan 2P0）；
- **同版本不同内容禁止重发**（设备按版本号比较，同号不升=修复永远下不去；
  历史教训 2.22.6 慢滴 bug 死锁）；
- **回退（activate 切回旧版）只对未升级设备有效**——已升级设备不会自动降级；
- 凭据管理：admin 密码仅会话内存使用，任何文件/提交不含密码；2026-10-04 密码曾入对话，
  已提醒用户改密。
