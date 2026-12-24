# OTA 管理平台方案（v4：Node.js 宿主进程，零新容器）

> 状态：**已终止（2026-10-01 用户决策）——不在本项目实施，移交其他项目实现**。
> 本文档为可直接复用的完整设计资产：业界调研+两轮互审（v2 5P0/11P1、v4 2P0/11P1）全部归并，
> 运行时实测定档（NAS Node v20.19.5+sql.js 零编译）。接管此方案的项目从 v4 文本起步即可。
> **本项目保留范围=设备端 OTA**（lib/OtaAgent+netSvc，已真机验收，方案见
> docs/OTA与心跳上报方案.md）+ NAS 静态 OTA 发版链（附录 M 已实施）。
> 日期：2026-10-01
> 诉求：①多项目固件管理（增删改查/上传/更新说明/回退）；②严格账号密码安全；
> ③设备激活量/在线量/首次与最新上线时间——**数据库存储，不再统计日志**。

## 0. 运行时实测定档（2026-10-01，全绿）

| 前提 | 实测结果 |
|---|---|
| Node.js | NAS 已装 **Node.js v20 套件**（/volume2/@appstore/Node.js_v20），`/usr/local/bin/node -v`=v20.19.5 正常执行（npm 10.8.2）——**零新增安装** |
| SQLite | better-sqlite3 编译路线死（NAS 无编译工具链，node-gyp 失败，npmmirror 镜像也救不了）；**sql.js（纯 wasm SQLite）全绿**：npmmirror 2 秒安装、建表/插入/查询/db.export() 导出全通——**零编译零原生依赖** |
| python3 | 3.8.15 模块齐（备胎运行时） |
| 端口 | 20002 空闲 |

**技术栈定档**：宿主 Node v20 常驻进程（`server.js`，node 内置 http 模块）+
依赖仅 2 个纯 JS 包（**sql.js** 数据库、**busboy** multipart 上传解析，均零编译 npmmirror 秒装）。
**不新建任何容器**；nginx 还是原来那个（仅加一个 conf.d 挂载）。

---

## 0. 业界案例调研结论（设计依据）

| 案例 | 借鉴点 | 扬弃 |
|---|---|---|
| **Eclipse hawkBit**（工业级 OTA 标杆，[官网](https://www.eclipse.org/hawkbit/)） | 概念模型：固件包(Software Module)→发布集→设备(Target，first/last seen)→灰度(Rollout)；设备直连 API 与管理 API 分离 | Java+MQTT+多服务太重，家用不引入，取数据模型骨架 |
| **Mender** | A/B 双分区+快速回退 | A/B 已有（app0/app1+bootloader 回滚已实施）；签名/防降级阶段 2 |
| **ESPHome/DIY HTTPUpdate 拉模式**（社区主流） | 设备 GET manifest→自更新，服务器只需发 JSON+bin | 与设备端现状一致——**平台必须兼容既有三契约，设备零改动** |
| **固件管理最佳实践**（[conclusive 清单](https://conclusive.tech/glossary/firmware-deployment-checklist-iot-devices/)、[Capgo](https://capgo.app/blog/staging-ota-updates-best-practices/)、[Arm 社区](https://community.arm.com/forums/f/internet-of-things-forum/57772/best-practices-for-managing-firmware-ota-updates-across-a-fleet-of-arm-based-edge-gateways-at-scale)） | 版本+changelog 强制；一键回退；staged rollout | 家用规模：灰度不做（字段留位注明无读取方）；回退语义见 P0-3 修正 |
| **安全 OTA/防降级**（[Silicon Logix](https://www.siliconlogix.it/en/article/secure-ota-updates-with-rollback-for-embedded-devices)） | 签名+版本计数 | 阶段 2 |

**结论**：小车队家用最优解=轻量自建（单体 Flask+SQLite+拉模式契约），概念取 hawkBit 骨架。

## 1. 总体架构

```
                    ┌─ 群晖 NAS ─────────────────────────────────────────────┐
浏览器/设备(公网或内网) → │ nginx:20001（既有容器，conf 挂载接管，全站反代）      │
                    │   proxy_pass → 192.168.30.100:20002（仅内网绑定）       │
                    │                                                          │
                    │ 宿主常驻进程：node server.js（:20002，Node v20 套件）     │
                    │   node:http + sql.js + busboy（依赖全纯 JS 零编译）      │
                    │   /volume2/docker/ota-admin/                            │
                    │     ├─ app/（server.js + package.json + web/ 前端）      │
                    │     ├─ data.db │ fw/<project>/ │ backup/                │
                    │   守护：群晖任务计划（开机触发 + 每分钟 watchdog 拉起）    │
                    │                                                          │
                    │ 设备三契约（base_url 不变！零设备操作）：                  │
                    │   GET /<proj>/hb?sn=&fw=&epoch=&bc= → 204+upsert         │
                    │   GET /<proj>/fw/manifest.json?t= → 动态(active)         │
                    │   GET /<proj>/fw/<file>.bin → 流式文件                   │
                    │                                                          │
                    │ 原 web/<proj> 静态内容下线删除（单一真源=DB+fw 目录）      │
                    └──────────────────────────────────────────────────────────┘
```

### 1.0 拓扑要点（v4：零新容器）

- **全走 20001**：nginx（既有容器）conf.d 挂载接管（宿主 `conf/` 已存在但空——官方镜像默认
  配置在镜像内无挂载，现状=root 指向 web/ 的默认 server）。挂载 `conf/ → /etc/nginx/conf.d`
  后放入我们的 `default.conf`：`listen 80` + `client_max_body_size 64m` + `location / {
  proxy_pass http://192.168.30.100:20002; X-Real-IP/XFF 头 }`。设备/管理/公网唯一入口=20001；
- **后端=宿主 Node 常驻进程**（非容器）：监听 `192.168.30.100:20002`（**仅内网网卡**，
  公网不可直达 → 唯一入口是反代 → X-Forwarded-For 不可伪造，限速按真实公网 IP 生效）；
- **守护**：群晖任务计划两条（GUI 一次性）——①开机触发拉起；②每分钟 watchdog。
  **互审 P1-1 修订：DSM"每分钟"默认只在起始小时内生效**（cron 生成 `0..59 HH * * *`）——
  GUI 必须把**首次运行时间 00:00、最后运行时间 23:59** 配成全天窗口；验收实测"kill 进程
  ≤2 分钟拉起"；若该 DSM 版本仍不覆盖全天→fallback：开机任务起常驻 while 循环 watchdog
  （sleep 60）+ 每 15 分钟"看门狗的看门狗"任务；
- **watchdog 细节**（P1-9）：node 二进制存在性检测（套件卸载=链接消失→写醒目状态行，不
  无声空转）；探活以 **TCP connect :20002 为主**（pidfile 仅用于 kill，防 PID 复用误判）；
  `flock -n` 全程持锁防双拉（第二个 watcher 立即退出；即便无 flock，第二进程 EADDRINUSE
  自退且不覆盖 pidfile——双防线）；套件升级 v20→v22 时 `/usr/local/bin/node` 符号链接路径
  不变+纯 JS 依赖无 ABI 约束=**升级路径安全**（写明为选型优点）；
- **设备零操作**：设备当前 base_url 就是 `http://192.168.30.100:20001/my4732radio`——nginx
  conf 切换瞬间，/hb 从静态文件变反代落库、manifest 从静态文件变动态生成，设备无感接管；
- **原静态逻辑下线**：切换后删除 `web/my4732radio/`；v2 "发布镜像机制"**取消**（单一真源=
  平台 DB+fw 目录；灾备=backup 子命令产物）；`web_ext/` 不动；
- nginx 容器重建窗口（~10-30s）：设备无感（连接失败静默，6h 周期重试）。

### 1.0.1 sql.js 持久化与进程协议（互审 v4 P0-2 修订：纪律不是库特性）

**flush 纪律（防静默回滚）**：
- **唯一 flush 函数**，且从 `db.export()` 到 `rename` **全程同步**（openSync→writeSync→
  **fsyncSync**→closeSync→renameSync）——严禁 async/回调跨越（旧快照的异步 rename 晚于
  新快照落盘=数据回滚，node 单线程防"同时"防不了"先后覆盖"）；写失败保留旧文件置回 dirty
  下轮重试；
- flush 时机分级：**新设备首条心跳（激活）与 gap>30min 的周期首跳即时 flush**（互审修正：
  否则崩溃窗口内新设备 first_seen 顺延最长 6h——不能称"无损"）；固件/账号/发布等管理写
  即时 flush；其余心跳计数 30s 节流批量；
- 丢数据窗口精确语义（页脚披露口径）：崩溃丢 hb_count 增量（≈0~1 次）+ last_seen 回退到
  上次 flush；
- 启动自检：`data.db` 头 `SQLite format 3\0` 校验（integrity_check 可选）；损坏→改名
  `data.db.bad-<ts>` + **拒绝启动并写醒目日志**（防 watchdog 拉起秒退 crash-loop），清理
  `*.tmp` 残留；
- 预算：500 台设备+千行 events 长期 <1MB，export 1-5ms+写盘 5-50ms；**警戒线：DB>50MB 或
  单次 flush>200ms → 切换宿主 python3.8+sqlite3 备胎**（export 产物=标准 SQLite 文件，可
  无损迁移——可移植性优点）；预编译语句用后 `free()` 防 WASM 泄漏。

**进程协议（互审 v4 P0-1 修订：常驻内存库 vs 离线操作）**：
- **离线子命令**：`node server.js --init-admin '<hash>' / --reset-admin '<hash>' / --unlock /
  --stats`——只在进程未运行时执行（**严禁 SSH 直改 data.db**：运行中改动会被内存副本
  下次 flush 覆盖=静默失效）；
- **维护锁**：`app/.maintenance` 存在时 watchdog 不拉起。部署器固定序列=置锁→
  `kill -TERM $(cat server.pid)`→等退出→离线子命令→启动→`/api/health` 验活→清锁；
- pidfile 仅 listen 成功后写；SIGTERM/SIGINT→flush→exit(0)；listen 失败（EADDRINUSE/
  EADDRNOTAVAIL=NAS 改 IP）不碰 pidfile 退出留日志；
- **热更协议**：上传 app.new→维护锁→kill→`app→app.old, app.new→app`→npm install（依赖变
  时）→启动验活→解锁（验收含"升级后版本号变+数据不丢"）；
- **崩溃面纪律**（P1-10）：所有流走 `stream.pipeline`/显式 error（下载中断/ECONNRESET/busboy
  error 不得冒泡）；顶层 try/catch→500 短文案；`uncaughtException/unhandledRejection`→
  log+flush+exit(1) 交 watchdog；验收含"下载中途断连 ×20，进程不退、库行数不变"。

### 1.1 设备契约钉死清单（互审 P0-1/P0-2，实现即验收）

manifest 响应**必须**满足：
- 字段恰好 `{version, url, size, sha256}`：`url` 为**项目相对路径** `/fw/firmware-<ver>.bin`
  （设备拼接 `base+url`；绝对/带项目前缀=404）；`sha256` 64 位小写 hex；
- 主体 <1KB（设备拒绝 >1024）、响应带 Content-Length、`Cache-Control: no-store`、
  路由容忍任意 `?t=` 查询参数（不报 400）；
- 固件下载走 `fs.createReadStream`+显式 `Content-Length`（自动；**禁止 chunked/生成器**——
  设备 `getSize()==-1` 即判失败；Range/ETag 不实现，无影响）；**全链路 gzip off**
  （nginx conf 显式锁死，见 §5.3）；
- `/hb` 返回 204 无 body（设备判 `code==200||204`）；
- 版本号校验=**设备端三段式等价**：`^\d{1,3}\.\d{1,3}\.\d{1,3}$` 且每段 ≤255 总长 ≤15
  （互审 P0-2：通用 semver 的 `2.22.0-rc1` 在设备侧静默永不升级——不是通用 semver！）。

## 2. 数据模型（SQLite，实现级约定见 §2.1）

```sql
users(id, username UNIQUE, pw_hash, created_at)                -- pbkdf2（库默认 600k 轮）
sessions(token_sha256 PK, user_id, csrf_token, expires_at)     -- cookie 明文/库存哈希+CSRF（P1-4/P1-6）
login_fails(ip PK, count, first_at, until)                     -- 登录限速
projects(id, name UNIQUE, description, active_fw_id, created_at)
firmware(id, project_id, version, notes, filename, size, sha256,
         channel DEFAULT'stable', created_at, deleted_at NULL) -- 软删；channel 无读取方（阶段2灰度留位）
devices(id, project_id, sn, first_seen, last_seen,
        fw_version, boot_count, hb_count, last_epoch,
        UNIQUE(project_id, sn))                                -- 统计真源
events(id, ts, user_id, action, project_id, fw_id, detail)     -- 审计（互审 P1-9）
```

### 2.1 关键语义与约束（互审 P0-3/P0-4/P0-5/P1-7 修订）

- **版本唯一**：`(project_id, version)` 唯一**含软删行**（版本号永久唯一，审计一致性；
  开发迭代升 patch——同版本重发的盲区已在真机验收踩过）；重复上传给出引导性报错；
- **发布与"回退"的真实语义**（P0-3，与 §3.3 先例对齐）：`active_fw_id` 指针=manifest 当前
  牵引版本。「设为当前」=发布（设备下次检查升级）；「回退」=指针指回历史版本——
  **只对未升级设备有效（撤下坏版本+恢复牵引），已升级设备不会自动降级**（设备仅
  version>当前 才升，协议特性）；已升级设备的处置='VV' 逐台回滚或发布更高版本修复。
  UI 回退按钮旁明示此限定；版本分布页=判断"谁已吃新版"的依据；
- **active 切换校验**：目标固件须 `project_id==本项目 && deleted_at IS NULL`；单事务完成
  （动态 manifest 读 DB 天然原子，无文件同步问题）；
- **项目名/路径定档（互审 P1-4）**：项目名 `^[a-z0-9][a-z0-9-]{0,31}$`（URL 前缀=DB 名=
  落盘目录三重身份，白名单即免疫穿越与遮蔽）；保留前缀 `api/admin/favicon.ico/health`；
  管理页固定 `/admin`；设备路由项目段用原始字符串匹配 DB（不 decode，防 %-编码绕过）；
- **fw 字段防存储型 XSS（互审 P1-11）**：入库前白名单 `^[0-9A-Za-z._-]{0,16}$`（不符置空但
  心跳仍 204——在线事实不受版本字符串影响）；UI 一律 textContent 转义（上传原始文件名同）；
  响应带 `X-Content-Type-Options: nosniff`；
- **心跳数据卫生**（P0-4，十行代码不是阶段 2）：`sn` 严格 `^[0-9A-Fa-f]{12}$` 归一化大写，
  不合法→400 **不写库**；project 不存在→404 **不自动建档**；`fw` 三段式宽容解析、
  `epoch/bc` 非数字取缺省；`epoch=0`（未对时）照常 upsert（在线事实成立）但 `last_epoch`
  不写 0；**在线一律按服务端 last_seen 判定**（不信任设备时钟）；管理页提供设备单行删除兜底；
- **固件落盘名服务端唯一化**（P0-5）：`fw/<project>/firmware-<version>.bin`（版本唯一=文件唯一），
  上传原始文件名仅存 DB 作展示——连传两个同名 `firmware.bin` 不可能再静默覆盖；
  上传表单支持选填 `release/manifest.json` 自动预填/互证 version/size/sha256（P2-4）；
- **删除语义**：固件=软删且 active 禁删（先切换）；项目删除=仅无任何 firmware 行（含软删）且
  无 devices 行（有设备行拒绝——删即丢统计，给二次确认入口）；
- **时间口径**：`*_seen/created_at` 统一 INTEGER UTC epoch（**服务端时钟**）；显示层转本地时区；
  `fw_version` 存设备上报字符串不加 FK（开发版库外版本 UI 标注"（不在库内）"）；
- **SQLite 纪律→v4 sql.js 口径**（P1-7 修订）：node 单线程无并发写问题；持久化/备份纪律见
  §1.0.1；外键约束 sql.js 默认关——**应用层保证**（active 切换校验/删除保护已在逻辑内）；
  版本迁移=启动时 `PRAGMA user_version` 比对+顺序升级脚本（幂等）。

## 3. 功能清单（对照诉求）

| 诉求 | 实现 |
|---|---|
| 项目管理 | 列表/新建/描述编辑/删除（约束见 §2.1）；卡片显示激活/在线/当前版本 |
| 固件版本增 | 上传 .bin（multipart，流式落盘 `.upload-<rand>.tmp` 边写边算 sha256）→ 服务端算
  size/sha256 → 版本号（三段式校验）+notes 必填；可选附带 manifest.json 自动互证；
  **bin 防呆（互审 P1-3）**：首字节必须 0xE9（ESP32 镜像魔数，不符 400）+ 大小上限=
  app 分区 6.25MB×1.02≈6.5MB（可配）——否则误传大文件发布会触发全场设备 failcnt 降级
  （mode 2→1 自动升级停摆，设备端 OTA_FAIL_LIMIT=3 实证行为） |
| 删 | 软删（active 禁删）；列表灰显可查 |
| 改 | notes/描述可编辑；**版本号与 sha256 不可改**（审计一致性） |
| 查 | 固件列表：版本/notes/大小/sha 前缀/时间/状态（当前·未发布·历史·已删） |
| 发布/回退 | active 指针一键切换（单事务）；**v3：发布镜像机制取消**——全站反代后 nginx 不再发静态文件，单一真源=平台 DB+fw 目录（v2 P1-8 双通道分叉问题随拓扑简化消解；灾备=backup 子命令产物） |
| 上传软件 | 见"增"；文件名服务端唯一化（§2.1） |
| 更新说明 | notes 多行文本（仅管理页，不下发 manifest 保 <1KB） |
| 安全 | §4 |
| 激活/在线统计 | 全部来自 devices 表：激活=行数、在线=last_seen 近 15min、首次/最新上线=first/last_seen、版本分布=fw_version 聚合、开机次数=boot_count（NVS 累计值，清空会回落，UI 不承诺单调）、心跳次数=hb_count；页脚诚实披露"在线=最近开过机（心跳=开机+6h 周期）+平台宕机期无补偿上报" |

管理页（登录后，移动端适配）：项目列表 → 项目详情（统计卡片+固件 Tab+设备 Tab+审计流）。
原生 JS 内嵌（无 CDN 依赖）。

## 4. 安全设计（"严格安全等级"）

1. **账号密码**：初始 admin 由**部署器在 PC 端生成**16 位随机密码（终端输出一次；经 SSH
   用宿主 python3.8 标准库 pbkdf2_hmac 生成 werkzeug 兼容哈希直接种子入库——**绝不经容器
   stdout（会落 docker 日志文件）**，互审 P1-3）；提供 `--reset-admin` 复位子命令；
   哈希=werkzeug `generate_password_hash` 默认（随库升级自动加强，P2-5）；
2. **会话**：cookie 值=`secrets.token_urlsafe(32)`（256bit）；**DB 存 sha256(token)**（DB 泄露≠
   会话可劫持）；HttpOnly+SameSite=Strict+7 天过期；改密销毁该用户全部会话；
   阶段 2 HTTPS 后加 Secure（预留开关）；
3. **登录限速**：同 IP 5 次失败锁 10 分钟；**v4 修订（互审 P1-2）**：node 侧加**可信来源
   白名单**——仅当 `req.socket.remoteAddress` 命中白名单（nginx 容器 bridge 网段/宿主 IP，
   部署联调首日打印实测来源并固化常量）才采信 `X-Real-IP`，否则取 socket 地址（内网直连
   20002 伪造 XFF 由白名单兜底——"仅内网绑定"不等于"不可直达"）；锁定检查在密码校验前；
   成功清零；统一失败文案+延时防枚举；`--unlock` 复位；**pbkdf2 必须异步**
   （`crypto.pbkdf2`，600k 轮在 NAS CPU ≈0.3-1s，Sync 版会卡死事件循环连同心跳，且登录
   前不受限速可被公网打满 CPU——异步+并发上限 2）；比较用 `crypto.timingSafeEqual`；
4. **CSRF**：SameSite=Strict 基线（实测 myds.me 在公共后缀列表，跨 DDNS 用户不同 site 无风险）
   **+ 会话绑定 CSRF token**（写操作要求 `X-CSRF-Token` 头，防同 site 异源，P1-6）；
5. **上传安全**：登录态+CSRF；文件名服务端唯一化（§2.1）+`path.basename`；busboy
   `limits:{fileSize, files:1, fields:8, parts:10}`+Content-Length 预检超限即 413+file
   流式落盘边写边算 sha256+完成后 stat 复核字节数；失败清理 tmp；
6. **设备端点公开**（设备无浏览器）：垃圾请求按 §2.1 数据卫生拒之门外（400/404 不写库）——
   公网扫描器不再永久污染统计；剩余披露：manifest/bin 公网可读（只读）、伪造合法 sn 仍可
   灌统计（阶段 2 加 per-project 心跳密钥；**"manifest 携带 token"不可行**——manifest 公开可查）；
   默认不加公网映射=最小暴露；
7. **传输**：P0 HTTP（现状一致，§8 披露）；远程管理走 VPN/DSM；**阶段 2 HTTPS 首选=群晖
   自带"控制面板→登录门户→反向代理"**（DSM 证书终结 TLS 到 20002，零容器改动，P2-7）；
8. **运行纪律**（P1-8 node 化）：无 `--inspect`；统一 500 短文案不吐堆栈；顶层 try/catch；
   `process.on(uncaughtException/unhandledRejection)`→log+flush+exit(1)（交 watchdog）；
   显式随机 `secret_key` 等价物（会话 token 熵源 `crypto.randomBytes`）；CSRF token 经登录
   响应下发给前端（写操作带 `X-CSRF-Token` 头）；`login_fails/sessions` 过期 GC；
9. **数据安全**：全目录在 /volume2/docker/ota-admin/（群晖快照覆盖）；部署器 `backup` 子命令
   （停写拷贝 db+fw）；审计表留痕发布/回退/软删/改密/删项目（P1-9）。

## 5. 部署与迁移（v4：两步 GUI + 一次切换，零新容器零构建）

0. **部署前置（互审 P1-5）**：
   - **存量导入 `--import-legacy`**：读 `web/my4732radio/fw/{manifest.json,bin}` 建
     项目行+固件行+复制进 `fw/my4732radio/`+sha256 与 manifest 互证+置 active——**不导入
     就删静态目录=设备 manifest 静默 404、OTA 能力消失**（设备端 manifest 失败静默不重试，
     只能等 6h 周期）；排列在"下线旧逻辑"之前；
   - **web/ 全量清点**：确认除 my4732radio 外无其他在用内容（切换=整站反代，一并切断；
     `web_ext/` 用途向用户确认）；
   - **用户抄录现有容器配置**（宿主 20001→容器端口映射、挂载清单）——部署器无 docker
     权限，此为回滚凭据；
1. **部署器**（`tools/ota_admin_deploy.py`，SSH 密钥通道）：生成全部产物（app/含 server.js+
   package.json+前端+watchdog.sh）→ 部署（.tmp+mv）→ 远程 `npm install`（npmmirror，**依赖
   精确版本+lock 入库**）→ 预检 20002 → 建 data/fw/backup → 生成 nginx conf →
   `--init-admin`（PC 端 hashlib.pbkdf2_hmac 生成 `pbkdf2:sha256:600000$salt$hex` 格式哈希，
   明文不过 NAS；**哈希格式=跨运行时契约**，node 端解析校验）→ 按 §1.0.1 维护锁协议首启
   （绝对路径 `/usr/local/bin/node`，`nohup … </dev/null >>log 2>&1 &` 完全脱离终端）→
   `/api/health` 验活 → 输出 GUI 指引；
2. **用户 GUI 第一步（守护，两条任务计划，一次性）**：控制面板→任务计划→新增→计划的
   任务→用户=autopush：①开机触发 `bash /volume2/docker/ota-admin/app/watchdog.sh`；
   ②每分钟跑同命令，**首次运行时间 00:00、最后运行时间 23:59（全天窗口，见 §1.0 拍板）**；
3. **用户 GUI 第二步（接管切换）**：Container Manager → 容器 → 编辑 nginx 容器 →
   添加挂载 `/volume2/docker/nginx-ota/conf` → `/etc/nginx/conf.d` → 保存（容器自动重建）。
   **禁忌（互审 P2-1）**：conf.d 挂载后目录绝不可为空（无 server 块=80 无监听，反代即死；
   回滚=摘挂载重建，不是删文件）；conf 内容要点：`listen 80 default_server` + `gzip off`
   （锁死 Content-Length 契约）+ `proxy_http_version 1.1` + `client_max_body_size 8m`（对齐
   §3 bin 防呆上限）；
4. **下线旧逻辑**：切换验证通过后（'V' 拿到动态 manifest+hasUpdate=0 实证），部署器删除
   `web/my4732radio/`（backup 存档）；
5. **发版链路交接（互审 P1-6）**：**静态上传路径（nas_deploy.py --deploy）废弃**；新发布=
   管理页上传（release_fw.py 仍负责升版本号+产出 bin/manifest 供上传互证）；阶段 2 可选
   API 化部署器直传平台；
6. **回退路径**：编辑 nginx 容器移除 conf.d 挂载（重建即回默认静态配置）+ 恢复
   `web/my4732radio/`（backup 存档）+ 停任务计划/停进程——整体回到静态时代，零破坏。

## 6. 实施计划与验收

- **工作量**：开发 3 天 + 部署联调 0.5 天 + 真机验收 0.5 天（v4 互审 P2-9：新增维护协议/
  bin 防呆/存量导入/崩溃纪律 ≈+0.5-1 天）；
- **验收清单**（互审补全）：
  1. 账号安全：错误密码 5 次→锁定+统一文案；`--unlock`/`--reset-admin` 可用；会话过期/登出
     API 全 401；CSRF 缺失的写操作被拒；
  2. 数据卫生：垃圾 sn（`sn=1`/无参/非法 hex）→400/404 且 devices 行数不变；未知项目 404 不建档；
  3. 固件 CRUD：建项目→上传 v1.0.0（notes 必填，`2.22.0-rc1`/`v1.2.3` 被拒）→设为当前→
     上传 v1.0.1→发布（动态 manifest 指向新版；v3 起镜像机制已取消）→回退到 v1.0.0→active 禁删→
     版本号重复（含软删后重传）拒绝→**连传两个同名 firmware.bin 磁盘两份文件、旧版 sha 一致**；
  4. 设备契约（**设备零操作无感接管**）：nginx conf 切换后设备不改动任何配置，'V' 触发检查→
     拉到平台动态 manifest（字段校验）→心跳落库（first_seen=last_seen=服务端时钟，管理页设备
     明细出现）→下载 bin sha256 与库一致；**公网域名** `ieomkg.myds.me:20001` 同路径三契约复测；
  5. 升级闭环：上传比设备新版本→发布→设备完成升级→管理页 fw_version 变为新版；
     **负向断言：已升级设备在回退指针后版本不变**（P0-3）；
  6. 统计口径：二次开机 first_seen 不变/last_seen 更新/boot_count 递增/hb_count 累计；
     epoch=0 心跳入库但 last_epoch 不为 0；
  7. 持久化与备份：**宿主重启/kill -9 后数据=最近一次 flush 快照**；空目录首启自动建库；
     重复启动幂等；backup 产物可恢复；**移除 conf.d 挂载回滚演练**（重建后回静态配置）；
     **watchdog 实测**：kill 进程 ≤2 分钟拉起（全天然任务窗口生效）；**热更演练**（升级后
     版本号变+数据不丢）；**断连压测**：下载中途断开 ×20，进程不退、库行数不变；
  8. 边界：`../`/非法项目名被拒；**bin 防呆**（非 0xE9 拒、>6.5MB 拒、nginx 侧 >8m 413）；
     500 统一短文案无堆栈、无 --inspect；20002 公网不可达；**切换验证**：--import-legacy 后
     设备不改动 'V' 拿到 2.21.0 动态 manifest 且 hasUpdate=0。

## 7. 阶段 2 留位（本期不做）

staged rollout 灰度（channel 字段已留、无读取方）、per-project 心跳密钥、固件签名（ed25519）、
anti-rollback 版本计数、群晖门户反代 HTTPS（首选路径）、多用户角色（**拍板点：当前单 admin，
"账号密码管理"若指多人账号请明示**）、设备分组/标签。

## 8. 拍板落实（v3）

1. **单管理员账号**：admin 单账号+管理页改密（多用户/角色=阶段 2）——已按此实现范围定档；
2. **全站 20001**：nginx 反代接管（用户 GUI 编辑容器加 conf.d 挂载，一次性）；20001 已有公网
   映射=管理页与设备端点的公网唯一入口（账号门禁+限速+CSRF+数据卫生四层防护；
   远程管理建议 VPN/DSM 门户，阶段 2 群晖门户 HTTPS）；**20002 仅内网绑定**（防绕过反代伪造 XFF）；
3. **附录 N 统计站方案作废**：本平台 devices 表覆盖其全部诉求且更强，不再实施；
4. **实施确认**：方案至此无未决项，确认后开工（开发 2 天+部署联调 0.5 天+真机验收 0.5 天）。

---

## 附：调研来源

- [Eclipse hawkBit](https://www.eclipse.org/hawkbit/)、[Mender.io](https://mender.io)、
  [ESPHome OTA](https://esphome.io/components/ota/esphome/)、
  [ESP32 OTA 社区实践](https://harizanov.com/2019/01/esp32-ota-firmware-update-using-compressed-firmware-image-over-http-s-mqtt-s/)、
  [固件部署清单](https://conclusive.tech/glossary/firmware-deployment-checklist-iot-devices/)、
  [灰度最佳实践（Capgo）](https://capgo.app/blog/staging-ota-updates-best-practices/)、
  [车队 OTA（Arm 社区）](https://community.arm.com/forums/f/internet-of-things-forum/57772/best-practices-for-managing-firmware-ota-updates-across-a-fleet-of-arm-based-edge-gateways-at-scale)、
  [staged rollout 演示](https://www.biot-med.com/resources/demo-over-the-air-firmware-updates-staged-rollout-and-rollback)、
  [安全 OTA（Silicon Logix）](https://www.siliconlogix.it/en/article/secure-ota-updates-with-rollback-for-embedded-devices)、
  [公共后缀列表（myds.me 收录实测）](https://publicsuffix.org/list/public_suffix_list.dat)

## 附录：互审记录（v2 归并）

互审代理（opt-review-ds4pro）报 5 P0 / 11 P1 / 8 P2，全部采纳：

| 级别 | 问题 | v2 处置 |
|---|---|---|
| P0-1 | 动态 manifest 契约未钉死（url 相对路径/Content-Length/<1KB/禁 chunked/?t= 容忍/禁 gzip） | §1.1 契约清单 |
| P0-2 | "semver 校验"≠设备三段式（-rc1 静默永不升级） | §1.1 版本校验=设备解析器等价 |
| P0-3 | 回退叙事错误（设备只升不降） | §2.1 回退真实语义+UI 明示+验收负向断言 |
| P0-4 | 公网扫描垃圾心跳永久污染统计库 | §2.1 数据卫生（sn 正则/404 不建档/epoch=0 处理/服务端时钟/删除兜底） |
| P0-5 | 上传同名 bin 静默覆盖→SHA 不符拒刷 | §2.1 服务端唯一化落盘名 |
| P1-1/2 | 部署现实（GUI 选路径/构建期 pip+钉版+清华源/user/预检端口） | §5 |
| P1-3 | 初始密码经容器 stdout 落 docker 日志 | §4.1 PC 端生成+SSH 种子+--reset-admin |
| P1-4/6 | session 明文入库；CSRF 缺 token | §4.2/4.4 |
| P1-5 | 限速口径（XFF/窗口/自锁副作用） | §4.3 |
| P1-7/10 | SQLite PRAGMA/事务/删除语义/时区口径/迁移框架 | §2.1 |
| P1-8 | 双通道分叉（灾备=陈旧通道） | §3 发布自动镜像+静态 hb 口径标注 |
| P1-9 | 缺审计 | events 表+审计流 |
| P1-11 | debug=RCE/413/secret_key | §4.8 运行纪律 |
| P2×8 | desc 列名/channel 留位/同版本重传口径/manifest 互证/pbkdf2 轮数/工期/HTTPS 群晖门户/语义脚注 | 分别归并相应节 |


## 附录 2：v4 互审记录（2 P0 / 11 P1 / 9 P2，已归并）

| 级别 | 问题 | v4 处置 |
|---|---|---|
| P0-1 | 常驻内存库 vs 离线操作：SSH 直改库被内存副本覆盖回滚；watchdog 拉起干扰停进程操作 | §1.0.1 离线子命令+维护锁+pidfile/SIGTERM 纪律+热更协议+哈希格式跨运行时契约定档 |
| P0-2 | "单线程天然串行"过强：异步交错=旧快照覆盖新快照；fsync 缺失；崩溃丢激活 | §1.0.1 唯一同步 flush+fsync+启动自检+新设备/周期首跳即时 flush+丢数据窗口精确语义 |
| P1-1 | DSM"每分钟"实为起始小时内（cron 0..59 HH） | §1.0 全天窗口 00:00-23:59+验收 kill≤2min 拉起+fallback 常驻循环 |
| P1-2 | XFF"不可伪造"过度声明（内网可直连） | §4.3 可信来源白名单（部署联调实测来源固化） |
| P1-3 | bin 无防呆：误传大文件→全场 failcnt 降级（OTA_FAIL_LIMIT=3 实证） | §3 首字节 0xE9+6.5MB 上限+负向验收 |
| P1-4 | 项目名/保留前缀/管理页路径无约束 | §2.1 字符集+保留前缀+/admin+原始串匹配 |
| P1-5 | 删静态目录前无存量导入=设备 OTA 静默消失 | §5.0 --import-legacy+web/ 清点+用户抄录容器配置 |
| P1-6 | 发版链路（nas_deploy --deploy）静默失效 | §5.5 静态路径废弃口径 |
| P1-7 | 验收残留矛盾（镜像/容器重启/debug） | §6 三处修正+断连压测/watchdog/热更/切换验证 |
| P1-8 | Flask 措辞残留+pbkdf2 必须异步+timingSafeEqual+CSRF 下发通道 | §1.1/§4.3/§4.5/§4.8 node 化落地 |
| P1-9 | watchdog 静默失败族（node 缺失/探活/双拉/套件升级） | §1.0 存在性检测+TCP 探活+flock 双防线+升级路径安全声明 |
| P1-10 | node 崩溃面（ECONNRESET 等未捕获→进程退→内存库回滚） | §1.0.1 pipeline/error 纪律+顶层兜底+断连 ×20 验收 |
| P1-11 | fw 字段存储型 XSS | §2.1 白名单+textContent+nosniff |
| P2×9 | nginx conf 建议稿/反代缓冲实测/实现细则清单/busboy 参数/在线口径文案/备份措辞/依赖钉版/日志轮转/工期 | 分别归并相应节 |
