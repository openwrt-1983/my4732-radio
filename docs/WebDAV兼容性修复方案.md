# WebDAV 客户端兼容性修复方案（OpenWrt 插件实测驱动）

> 状态：**已实施 + 真机验收 PASS（2026-11-19，COM43 已烧录）**；v2 互审 PASS-WITH-NITS，全部意见已吸收
> 起因：用户反馈「OpenWrt 下的 WebDAV 插件，本项目的 WebDAV 协议不支持」
> 取证日期：2026-11-19；取证环境：本机真实服务端（rclone v1.76 / alist latest / lighttpd 1.4.49）
> 关联：[WebDAV订阅播放方案.md](WebDAV订阅播放方案.md) §9.3/§9.4/§13、AGENTS.md 坑 10

## 1. 实测结论

用与固件 `worker_propfind_impl` **完全相同的请求字节**打真实服务端，再把响应喂给
`lib/WebDav/WebDav.cpp` 编译的设备端解析链：

| 服务端形态 | 列表 | 进子目录 | 播放 | 判定 |
|---|---|---|---|---|
| rclone `serve webdav`（根挂载，Go `x/net/webdav`） | ✅ | ✅ | ✅ | 正常 |
| **alist（默认 `/dav` 子路径）** | ⚠️ 多一行假目录 | ❌ 404 | ❌ 404 | **整链不可用** |
| **lighttpd ≤1.4.54（href 为绝对 URL）** | ⚠️ 多一行假目录 | ❌ | ❌ | **整链不可用** |
| lighttpd ≥1.4.55 / nginx-dav-ext 子路径挂载 | ⚠️ | ❌ | ❌ | 同 alist（源码确认 href 含挂载前缀） |
| 默认命名空间 XML（`<multistatus xmlns="DAV:">` 裸标签） | ❌ 0 条 | — | — | 解析器不认 |

关键原始证据（本机抓包）：

- alist：`<D:href>/dav/notes.txt</D:href>`，`GET /dav/dav/notes.txt` → **404**；
  `PROPFIND /dav//dav/三体一/` → **404**；不带 `/dav` 的 `PROPFIND /` → **405**。
- lighttpd 1.4.49：`<D:href>http://127.0.0.1:18082/notes.txt</D:href>`（源码
  `mod_webdav.c:1473-1478` 显式拼 `scheme://authority + path`；1.4.50/1.4.53 同，
  1.4.55 起改为相对 href）。

**补充实锤（互审 P0-1 追加）**：`WebDavCfg.c:98-99` 与门户 JS 镜像同款校验
「URL 只允许 `scheme://host[:port]/`」，**用户连 `/dav` 都填不进去**——配根地址则
alist 返回 405。这是「不支持」最直接的形态，也是 v1 方案的最大漏洞（basePath 机制
在产品侧不可达）。

## 2. 根因

| 编号 | 根因 | 代码位置 | 后果 |
|---|---|---|---|
| R1 | **配置契约禁路径**：URL 字段拒收 `/dav` 等路径 | `WebDavCfg.c:96-99`；`tools/gen_prov_page.py` wdCfgClean；`RemoteCtl.cpp` 走 C 版 | alist/filebrowser/nginx location 等子路径挂载**无法配置**；配根 → 405 |
| R2 | **URL 语义错**：把 `D:href` 当「URL 后缀」拼在 `cfgUrl` 后；RFC 4918 中 href 是服务器根相对路径（或绝对 URI） | `WebDavUI.cpp:950-965` `build_full_url`；`:519-600` 请求路径 = `cfgUrl + dirPath` | 子路径挂载前缀重复 → 进目录/播放 404 |
| R2b | **请求路径拼接产生开头双斜杠**：`cfgUrl` 尾 `/` + `dirPath` 头 `/` → `//dav/` | `WebDavUI.cpp:537-548`（`url` 补尾 `/` 后 `strncat(url, dp)`） | **alist 对 `PROPFIND //dav/` 实测 405**；即使「根 URL + 初始目录=/dav/」形态今天也不可用 |
| R3 | **绝对 URI href 未识别** | 同上 | 旧版 lighttpd → `http://host/http%3A//host/...` → 404 |
| R4 | **XML 命名空间硬编码**：只认 `D:`/`d:`，结束标签同样 | `WebDav.cpp:175-182`、`:271-284` | 默认命名空间/其他前缀 → 静默 0 条 |
| R5 | 自条目只按「名字」且只查首条 | `WebDavUI.cpp:900-905`（http）、`:503-508`（TLS） | 假目录残留；条目乱序时剥不掉 |
| R6 | `<D:collection .../>` 带属性不匹配 | `WebDav.cpp:180-181` | 仅靠 href 尾斜杠兜底判目录 |
| R7 | 头部只认 `\r\n\r\n`（三处 body 定位） | `WebDavUI.cpp:808/849/454` | LF-only 响应 → -111 |
| R8 | 仅 Basic 认证且 401 提示误导 | `WebDavUI.cpp:729-751`、`:1450` | Digest 服务端报「用户名或密码错误」 |

## 3. 修复设计

### 3.0 形态决策（互审 P0-1）

**双形态并存**（超集，存量零破坏）：

1. **URL 允许带路径**：`http://host:5244/dav/` → `basePath=/dav/`，初始目录按挂载点相对（空=挂载根）。
2. **URL 根地址 + 初始目录**（现行契约）：`http://host:5244/` + dir=`/dav/` → `basePath=/`，
   请求路径 = `/dav/`，href `/dav/x` 原样保留（结果等价）。

用户两种填法都能用；门户保留「初始目录」字段并在提示里说明两种写法。

### 3.1 配置契约放宽（R1）

- `WebDavCfg.c`：URL 规则从「`/` 后必须为空或仅一个 `/`」改为：
  - 允许路径段：`/` 后可为任意段（压缩连续 `/`、补尾 `/`）；
  - 仍禁 `?` `#` `@` `%`，并新增禁 `"` `\`（RFC 3986 非法；防 RC 回显转义膨胀，
    互审 v2 P2-4）；
  - 可见 ASCII、UTF-8 不涉及（URL 必须 ASCII）；
  - 长度上限 96 → **128 字节**（`WdCfgOut.url` 100 → 132；`WDAV_CFG_URL_CAP` 同步）。
- **三端同步清单（互审 v2 P1-2 补全，共 5 处实现 + 2 处文案）**：
  1. `tools/gen_prov_page.py` 的 `wdCfgClean` 镜像 + `check.js` 用例；
  2. `tools/gen_prov_page.py:173` hint 文案「只允许根地址」与 `:165` placeholder 同步
     （placeholder 补带路径示例）；
  3. `sim/portal/mock_server.py:431-433` **第四份独立实现**（mock 422 文案）；
  4. `lib/WifiProv/WifiProv.cpp:1410` 英文文案（去掉 "fill WebDAV root only"）；
  5. `RemoteCtl.cpp` 走 C 版自动一致；`test_webdav` native 用例；文档 §9.3 规则表。

### 3.2 纯逻辑层（`lib/WebDav`，native 可测）

```c
/* cfgUrl → origin(scheme://host[:port]) + basePath(归一为 "/" 或 "/dav/"，含尾斜杠) */
int webdav_cfg_split(const char *cfgUrl, char *origin, size_t originCap,
                     char *basePath, size_t basePathCap);

/* 服务端 href（percent-decoded UTF-8）→ 挂载点相对路径（"/" 或 "/三体一/"）：
 *   步骤顺序执行（非互斥）：
 *   1) 绝对 URI（http:// / https://，scheme 大小写不敏感）→ 取 path 段；
 *   2) 若 path 以 basePath 段级起头（basePath="/" 时跳过）→ 剥掉 basePath；
 *   3) 其余 → 原样补前导 '/'（已是挂载点相对）。 */
size_t webdav_href_to_rel(const char *basePath, const char *href,
                          char *out, size_t cap);

/* 挂载点相对路径 → 请求路径（basePath + rel，单斜杠连接；根="/dav/"） */
size_t webdav_rel_to_reqpath(const char *basePath, const char *rel,
                             char *out, size_t cap);

/* 头部块分隔符定位：兼容 \r\n\r\n 与 \n\n，出参 headLen（含分隔符） */
int webdav_find_head_end(const char *buf, size_t len, size_t *headLen);
```

**测试向量（互审 P2-1，必须落 native 用例）**：

| basePath | href | 期望 rel |
|---|---|---|
| `/dav/` | `/dav/三体/` | `/三体/` |
| `/dav/` | `/davish/x` | `/davish/x`（段级比较，不误剥） |
| `/dav/` | `/dav` | `/`（恰等挂载根） |
| `/dav/` | `三体/x.mp3` | `/三体/x.mp3`（无前导斜杠） |
| `/` | `/dav/三体/` | `/dav/三体/`（根挂载不剥） |
| `/dav/` | `HTTP://host:80/dav/x` | `/x`（绝对 URI 大写 scheme → 取 path → 再剥） |
| `/dav/` | `http://host/davish/x` | `/davish/x` |
| `/` | `http://host:18082/notes.txt` | `/notes.txt`（lighttpd 根挂载 A3 主形态） |
| `/dav/` | `/` | `/`（自条目根 href） |
| 判等 | `curDir=""` vs `href="/"` | 相等（归一口径：空→"/"，尾 `/` 保留） |

### 3.3 扫描器命名空间无关（R4/R6，互审 P1-1）

- 自写轻量标签扫描：`<[prefix:]name attr...>` / `</[prefix:]name>`，按 **local name**
  匹配 `href` / `getcontentlength` / `collection` / `response`。
- **标签名边界硬约定**：开标签 local name 后一字符必须 ∈ {`>`, `/`, 空白}；闭标签后必须是 `>`。
  防 `<D:responsedescription>` 被当成 `</D:response>`（RFC 4918 §14.26 合法元素，现行代码已带此雷）。
- 属性值内的 `>` 用引号态跳过；`<collection/>`、`<collection></collection>`、
  `<collection xmlns=.../>` 均识别。
- 流式半包语义（8KB 缓冲、跨 feed 拼接、缓冲满丢半）保持不变。

### 3.4 WebDavUI 改动（R2/R3/R5/R7/R8）

1. `davCreate`：`webdav_cfg_split(cfgUrl)` → `s_origin` / `s_basePath`。
2. **响应解析抽公共函数**（互审 P0-2）：`worker_parse_multistatus(rbuf, rlen, dirSnap)`，
   http/https 两路共用（条目回调 + href 归一 + 自条目剥离 + body 定位 + 头解析）；
   消灭现有两份复制漂移（`WebDavUI.cpp:445-520` vs `:838-927`）。
3. 请求路径：`webdav_rel_to_reqpath(s_basePath, s_curDir)`（替代 `cfgUrl + dirPath`，**单斜杠连接**，
   消除 `//`；R2b 实测 alist 对 `//dav/` 返回 405）。
4. 条目回调：`webdav_href_to_rel(s_basePath, e->href)` 后存 `s_entries[].href`。
5. `build_full_url`：`s_origin + percent-encode(reqpath)`。
6. **自条目剥离全表扫描**（互审 P1-2）：遍历 ≤256 条，移除 rel 路径与 `s_curDir` 归一后相等的项。
7. **上翻钳位**（互审 v2 P1-1）：`go_parent_dir` 与 RC `a==-1` 共用同一小函数；
   下界 = `s_basePath` 与 `s_cfgDir` 中**更深者**：parent 结果为空时，
   - basePath≠"/"（形态 A）→ 停 ""（WD_LIST，请求 `basePath`）；
   - basePath="/" 且 cfgDir 非空且当前在 cfgDir 之下（形态 B）→ 停在 cfgDir（WD_FILES）；
   - 否则停 ""。
   防形态 B 上翻到服务器根触发 alist 405。
8. **401 / Content-Encoding 诊断**（互审 P1-4 / v2 P2-3）：**收进 `worker_parse_multistatus`**，
   http/TLS 两路共用：401 解析 `WWW-Authenticate` scheme，Digest → -402 专属文案；
   `Content-Encoding` 非 identity → -117 专属文案；串口各打一行。
9. 头部解析三处统一走 `webdav_find_head_end`（互审 P2-6）。

### 3.5 sim

- 假体 PROPFIND 保持根挂载样本（basePath="/"）零变化；
- 新增场景 `wdavdav`：cfgUrl 带 `/dav/`、假体产出**带 `/dav/` 的原始 href**，走同款
  `webdav_href_to_rel` 归一（互审 P2-4，场景必须过新纯函数，不能硬编码已归一 href）。

## 4. 影响面（全局自检）

| 模块 | 影响 | 验证 |
|---|---|---|
| `lib/WebDav` | 扫描器重写 + 4 个纯函数 | `pio test -e native`（新增/既有用例） |
| `lib/WebDav/WebDavCfg.c/.h` | URL 允许路径、禁 `"` `\`、上限 96→128 | native 用例 + 门户 |
| `lib/WifiProv` | 英文错误文案同步（去 "fill WebDAV root only"） | 走查 |
| `sim/portal/mock_server.py` | 第四份校验实现同步 + mock 422 文案 | `node check.js` + mock 场景 |
| `lib/WebDavUI` | URL 拼接/请求路径/自条目/头部/401 诊断 | 真实服务端回归 + 真机 |
| `lib/RemoteCtl` | 走 C 版校验自动一致；无代码改动 | 走查 + RC 配置页回归 |
| `tools/gen_prov_page.py` + `check.js` | JS 镜像校验同步 + 用例 | `node check.js` |
| RC 网盘页签 | 复用 `s_curDir`/`entry.href`，语义不变 | RC 导航/点播回归（新增验收项） |
| 播放链 | 仅 URL 字符串变化 | `netradio_cmd_play_ext_ex` 不变；真机播放 |
| sim | 假体 href 语义不变；新增 `wdavdav` | `build_sim.py` + `build_sim_win.py` 双编 |
| Synology（现网在用） | 根挂载 + `D:` + chunked → 路径逐字节不变 | 既有抓包样本 + 真机 |
| 文档 | WebDAV 方案 §9.3/§9.4/§13 增补兼容矩阵 | — |

不触碰：AudioI2S / NetRadio 仲裁 / 推送栈 / OTA / 门户其他段。

**挂账（存量，不在本期）**：IPv6 字面量 host 解析按首冒号截断（互审 P2-5）；
`WDAV_HREF_CAP=512` 对超长绝对 URI 的静默丢弃（本期加一行日志，不扩容）。

## 5. 验收矩阵

| 编号 | 场景 | 判据 |
|---|---|---|
| A1 | rclone 根挂载 | 列表/进目录/播放 URL 全部 207/200 |
| A2 | alist `/dav`（URL 带路径） | 无假目录；进目录 207；播放 200；上翻到 `/dav/` 停 |
| A2b | alist `/dav`（根 URL + dir=`/dav/`） | 同 A2（双形态等价） |
| A3 | lighttpd 1.4.49 绝对 href | 同上 |
| A4 | 默认命名空间 + `<D:responsedescription>` 合成样本 | 条目 ≥2 且不吞条目 |
| A5 | Synology 既有样本（D: + chunked + 根） | 条目数与现网一致 |
| A6 | LF-only 头 | 能解析 |
| A7 | `test_webdav` native | 全绿 |
| A8 | 门户 URL 带 `/dav/` 保存/回读 | `node check.js` + 浏览器走查 |
| A9 | sim 双编 + `wdavdav` 场景出图 | 列表/标题/导航正常 |
| A10 | RC 网盘页签导航/点播 | 与设备同款结果 |
| A11 | 真机（待用户提供插件/URL） | 用户确认可用 |

## 6. 明确不做（本期）

- Digest 认证实现（需 MD5 + challenge 流程，单独立项）；本期只做 401 scheme 识别与专属提示。
- gzip 响应解压（客户端不发 `Accept-Encoding`）；仅加 `Content-Encoding` 异常报错。
- 服务端写操作（PUT/MKCOL），本功能只读浏览。

## 8. 实施记录（2026-11-19）

- `lib/WebDav`：扫描器重写为命名空间无关（标签边界 + 属性引号态 + 任意前缀）；
  新增 `webdav_cfg_split` / `webdav_href_to_rel` / `webdav_rel_to_reqpath` /
  `webdav_find_head_end` / `webdav_auth_scheme` / `webdav_content_encoding`。
- `lib/WebDavUI`：`s_origin/s_basePath/s_rootDir` 派生；请求路径单斜杠拼接；
  http/TLS 共用 `worker_parse_multistatus`；条目回调做 href 归一；自条目全表剥离；
  上翻钳位 `parent_dir_of`；401 Digest → -402、Content-Encoding → -117；
  sim 假体走同款归一 + `wdavdav` 场景。
- `lib/WebDav/WebDavCfg.c/.h`：URL 允许路径、上限 128、禁 `"` `\`；门户 JS 镜像、
  `sim/portal/mock_server.py`、`WifiProv.cpp` 文案同步。
- 验证：native 36/36；门户 check.js 331/331；固件编译过（Flash 83.8%）；
  sim 双编 + `wdavdav` 出图（无假目录）；真实服务端 E2E 四场景全 207/207/206
  （rclone 根挂载 / alist URL 带 `/dav/` / alist 根 URL+初始目录 / lighttpd 绝对 href）。
- **真机验收（2026-11-19 已烧录 COM43，全过）**：四配置逐一验证「列表→进目录→播放」并到
  `[handoff] first-pcm`（真实 PCM）：
  1. alist URL 带 `/dav/`：root 3 条 → `/三体一/` 4 条 → doPlay `…/dav/三体一/001…mp3` → PCM；
  2. alist 根 URL + 初始目录 `/dav/`：root `dir=/dav/` 3 条 → `dir=/dav/三体一/` 4 条 → 同一 URL → PCM；
  3. lighttpd（绝对 href）：root 3 条 → `/三体一/` 4 条 → doPlay `…:18084/三体一/001…mp3` → PCM；
  4. rclone 根挂载（回归）：root 3 条 → `/三体一/` 4 条 → doPlay `…:18083/三体一/001…mp3` → PCM。
  上翻钳位实测：`/dav/三体一/` 双击上翻 → `dir=/dav/`；在 `/dav/` 再上翻仍 `dir=/dav/`（旧实现此处发 `/` → alist 405）。
- **观察（非本批缺陷）**：同一上电会话连跑四配置后，T4 出现 `term reason=4(DECODE_FAIL)`，
  当时 `maxblk=11764 < 16KB(DMA8)`；冷启动单跑 rclone `maxblk=15860` 正常出 PCM。
  属既有内存碎片约束（DMA 降档/解码器内部 RAM 申请），与本批 URL/解析改动无关，登记备查。
- **发版注记**：本次真机验收烧的是本地构建，**FW_VERSION 仍为 2.26.44（未 bump）**；
  正式发版/OTA 前须 bump 到 2.26.45 并重编重烧（防「同号不同 id」覆盖坑）。
- **设备配置状态**：验收写入的 NVS 配置为实验室 rclone（`http://192.168.68.251:18083/`），
  测试服务已停；用户需在门户/RC/`w` 钩子重填自己的 NAS 或路由器 WebDAV 配置。



- 风险：href 前缀判定用段级启发式，极端反代改写可能误判；`cfgUrl` 双形态并存，
  出错仅影响新增判定，可回退到「根 URL + 初始目录」形态。
- 回退：改动集中在 `lib/WebDav`（纯逻辑）+ `WebDavUI` URL/解析段 + 配置校验，单提交可 revert。
