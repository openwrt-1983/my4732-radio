/**
 * rc_app.js v5 —— MyRadio 遥控（NAS 托管；docs/远程控制三屏重构方案.md §3，2026-11-13 用户批图）
 *
 * 三屏：发现（圆节点扫描，默认）/ 主页（严格照示意图框架）/ 配置（整页切换）。
 * 进入路由：RC_HOST_FROM="device"（固件壳）=hostname 即设备 → 直进主页；
 * "ask"（独立壳/APP）→ 发现页。验证码流程位预留（用户定案暂不做）。
 * 主页框架（不得随意调整）：顶栏（品牌+四 Tab+右上「<设备名」返回）→ 内容区播放页 →
 * 睡眠定时横条 → 双列（左=列表清单随 Tab 收窄，右=条目列表+表头）。
 * 端点：v1.1 契约 14 + v2 批1（fm/bands、fm/band、netsrcs、netstations src 参）。
 */
(function () {
  "use strict";
  document.body.className = ((document.body.className || "") + " rc-app").trim();

  var h = location.hostname || "";
  var hostIsDev = window.RC_HOST_FROM === "device" && /^\d{1,3}(\.\d{1,3}){3}$/.test(h);
  var g_ip = localStorage.rc_ip || (hostIsDev ? h : "192.168.68.211");
  var g_devName = localStorage.rc_devname || "";
  var g_devs = [];
  /* 缓存设备表只信任 ip/name/fw：online 状态一律从「检测中」起步（2026-11-17 用户
   * 报障「重新扫描先全变可用、突然又全变不可用」——旧实现把上次会话的在线标记
   * 直接画在发现页，离线设备在扫描前冒充在线，扫描结束才被一次性翻成离线；
   * 另：启动静默探测旧实现只在成功时改状态，失败保持缓存值，离线设备可以
   * 永远显示在线。现行：进发现页先统一置「检测中」，由真实探测逐台裁决） */
  try {
    g_devs = (JSON.parse(localStorage.rc_devices || "[]") || []).map(function (d) {
      return { ip: d.ip, name: d.name || "", fw: d.fw || "", online: false, chk: true };
    });
  } catch (e) { g_devs = []; }
  var g_scr = hostIsDev ? "home" : "dev"; /* dev | home | cfg（cfg=独立配置屏，IA 重排） */
  /* 桌面托盘宿主（RcDesk）显式可见性钩子：WebView2 的 Controller.IsVisible=false
   * 不保证页面 document.hidden 翻转（2026-11-19 实测 visibilitychange 不触发），
   * 由宿主在隐藏/显示时直接调用，保证 SSE/轮询立即让出/恢复（方案 §7/P0-1）。 */
  var g_forceHidden = false;
  window.__rcdeskSetHidden = function (h) {
    g_forceHidden = !!h;
    try { if (window.ipc) window.ipc.postMessage("vis:" + (h ? 1 : 0)); } catch (e) {}
    pollGate();
    /* 诊断回执：隐藏后 400ms 上报 g_es 状态（-1=null 已断；2=CLOSED） */
    setTimeout(function () {
      try {
        if (window.ipc) window.ipc.postMessage("es:" + (g_es ? g_es.readyState : -1));
      } catch (e) {}
    }, 400);
  };
  var g_tab = "fav"; /* home 内四 Tab：fav | net | fm | pod（IA 重排 2026-11-14） */
  var g_off = 0, g_total = 0, g_stations = [];
  var g_lastWrite = 0, g_volTimer = null, g_online = null;
  var g_lastStatus = null;
  var g_statusCacheMs = 0;
  var g_pollTimer = null;
  var g_scanning = false;
  /* 左列选中态（net: {src,v,name}；fm: {band,name}） */
  var g_sel = { net: null, fm: null };
  var g_srcs = null, g_bands = null, g_presets = null;
  /* 频段切换账（2026-11-17 用户报障）：乐观选中 band id（-1=无；点击即高亮，
   * 设备 status 确认后清）；g_presetsBand=当前列表归属波段名（loadPresets 写）；
   * g_presetsTs=节流锚（SSE 250ms 推流下 render 每拍都调，防 4req/s 刷设备） */
  var g_fmBandPending = -1, g_presetsBand = null, g_presetsTs = 0;
  var g_presetsDirty = false; /* 别名改名/清空后预置列表需重拉（配置页应用时置位） */
  var g_presetsReqGen = 0; /* 分页请求代际：切设备/波段后丢弃迟到响应 */
  var g_aliasCap = false;  /* 新固件能力位（status fm.aliasRev/aliasSession 存在） */
  var g_aliasPending = null; /* {session,rev,band,khz,clear,name,t}：等设备应用后才算成功 */
  var g_rnBusy = false, g_rnIme = false, g_rnCtx = null;
  /* WebDav Tab 真形化状态（docs/远程控制WebDAV页签方案.md §7；2026-11-14）：
   * cfg=设备已配置 WebDAV；gen=浏览代数（status wd 块下发，变化即重拉全量）；
   * dirs/files=当前目录条目拆栏（设备侧同一份列表）；busy/fail=worker 加载态 */
  var g_wd = { cfg: null, gen: -1, busy: false, fail: 0, dirName: "",
               dirs: [], files: [], total: 0, pulling: false, healAt: 0,
               everLoaded: false, /* 本会话是否见过任何条目（首载自愈的界碑：
                                   * 见过=用户可能主动停在空目录，不再跳根） */
               pendingName: "" }; /* 刚点击、正在读取的目录名（行内转圈图标用；
                                   * 渲染条件=busy&&名字匹配，stale 拒时轮询自愈） */
  /* 收藏 Tab（IA 重排 2026-11-14）：数据=既有 /api/rc/favs，回放=既有 /api/rc/fav/recall */
  var g_fav = { list: [], filter: "all", err: false };
  /* 配置页（IA 重构 2026-11-15）：三组导航+子项内容；dirty=表单节未保存改动 */
  var g_cfg = { group: "src", sub: "netradio", dirty: {} };
  /* 保存回执（跨重渲保留）：cfgRenderSub/cfgRenderSubDone 重建 #cfgMsg 后回填，
   * 否则「已保存」在成功后的自动重渲里被清空（2026-11-15 用户报无反馈）。 */
  var g_cfgMsg = { text: "", err: false };
  /* 配置子项渲染代数：内容源分支是「先取 cfg 后渲染」，用户快速切子项时旧请求
   * 回来会把新子项覆盖回旧模板（2026-11-15 真机复现：天气页被网收模板顶掉，
   * 保存钮点到旧 DOM=无反馈/报错）。回调必须校验代数。 */
  var g_cfgRenderGen = 0;

  var root = document.getElementById("rcroot") || document.body;

  var DSEG_FONT_CSS = "@font-face{font-family:'DSEG7';src:url(data:font/woff2;base64,d09GMgABAAAAABQAAA4AAAAAWXwAABOmAAEAAAAAAAAAAAAAAAAAAAAAAAAAAAAAP0ZGVE0cGhwGYACCcggEEQgKt2CmLwuBEgABNgIkA4E2BCAF8BwHgTIbQk9RlIzWQERRmycpMipqBePkGHx5EMflWdAgMsLoHoS7iAp1Xr6iP2lssOsYjYlncg2yq6p7tHuC3geQL0TMKGdCwibr3Zb5BQwWS0JQrxAGgTEIhBIIHMKTTIn9/bkn8IMr1iU2s0bbLQGm3vofIG/gpXv9qLepdrifmRHk8x1XDxs5ZkLAAZx3qd7IsBidQeIkYZ+LprpI8b+W/033Rrk1tUJFtUKtjk5j7+97D9StU12FZKprHGlI+RGmZ6b/S2S1m+0vJDK6EFVyWWiMQoGLFuOxOCx+31ppARMX4bBDKj6WjIrxt7+7qi43h7MbIJTcMD0HswECoSOJFIFQeTEeVaJchMP7sfnai+I5hBOPGMP63e6vzZnv9/65tKdiggnGDGIQg1crhAmFEHPW8uGzBOGinM0Bjmw5TuEnBIAAcPuzzz4AuGZ2ej0APJh8WQUCAAApSlgABRAAAbCTNj0EjqiD9BCA4eznkD/7UIASTcAE0y8EAOFvn2xshJ49zDtAYqYByK2Y7qT79ciQruU3QLGT9MdkhQPkyGEA+mw4SpSm0Z7/AHqs2fGQJiP9+ffNPXddd9klc4iFjizIFyteF5RzDzAzwju5BcJV5lE5eXiCwgFhQu9M/a1nXEiljXU+AAAr1tc0y4uyqpu264dxmpd18/D08vbxxcJ/2M/Cc/XbAIDsnLDf/8PHAXIChBcg/raLSwEbV31TguBRHA6Lw2MJeBSPw7CFDCQy9jMNh+5nSyFioLkLt7ELE/JygsDzQg0PEhRDpQzGblxRURE1oZ4KkMlGgak05ESWCN0Vo0R4fhe5JvlFkOSk2VhJTqIuIlwqMupu+/z01sHts4sdS3M7hrbNxFkwksoxSDxKMJYxSLxIm0dLNZhJWcRJN5lTCZVYkqAqSc1iCZWEk7yyQyOjMiNqR9o8yeAvzuPxIw1M0qH6xFDKM4DOLEVhpDid4/m7n7o3VZ0jhg0pzxTfZ2bRJF7jogKX9M8DhPIkjHdCRpgHkEcVdWSMB1YB912GeYU5o6ICrTO5UtxSlMFy12xcDbmtIk6tCMVLdFetyowgl9qNh4cvhtFlFTR2iaRs6X9JrTzjZcAH6S+KF9/qnY0/a+Ntf/ly4uXLcHmozf2/WsP/uexD0RH4uVjhUnLS6eT6SwpFX+I72QU/mX+SlKyl+oZ4J4q69KFDij9fGhbbOpaUWc4ZVHpkzrOTTmgW5A3gd+oaWM4J8I/8RGEY9g/oCzJWUHISHUzXRbO32IWR+LnbGl949qZjtfoFQYF189NdOl1b++sC2R35QxamWrYMRBiaq3VHMKuwhqUZCDAbh6xa/s6MLBLZxuPbx6wTBbyH3nm20PHa3GfTEW7ZMjnSzckrE6y2cF2IDcFxfh1E1GZstfGGORh5aiRFnGqQUiIcmmNV5d9W4y+h4vHPkFE0uAKtdOjk/RfcraMuUwdg4UF7CWzvn8Dis8Nennu0bAhDW/PrmDqulWsOT/7QEsL+EQkANR+n4FMP0mSdf4skmXePqm71/0SgP38HQoQCJvRYaJsdqMUJ/2OUz6KYYugDQJ4AzgHMjZx4F/D/xOyQ1UIjkB2KXUF/uXMw8d3J9DUCWft+l/D9sxCAPxsCPH6M5P7ubAAAoBYTqxe666QpQsF7RbHhFWNZqhRLNXcVR6pixVOupxIz6HolRbXflfRqonYlQ2P8T1ckNd6DQWYxgHaApggjJxUl8kcxciOpWDbZoThq+ap4FlVRYt6NV1JselxJn4MZsZKxfBwfW5HaeGz/WzOI4JAWOrhC74jVk04EBVxITg9taIrLfrhxRNC9yC200HOcydKNG51Ic/d5EasTUYgT8F4nu/072V6ehILnIPHO6rtttDkS3ke3uHhed0bHrOs+SWS7SJELPC9R4d68QGsDwbKkBvogKZKXxN9e3kyNd7Z/9563og1a3uqh9Vbw7JdQXXdYuhZ9jDtPQg9C927JQTz7DrNEA9tDs0qAdXdP4UP4IuO+9EyoxsP+EM/7QgxL0hR0K/Lomfe2kYtuo8dnuW6SLaHICobRaEvKC3XqTpcHl344Qb+uoo2kX169mhhawGsYXHyPyB3LHyeG9o/rLf16fZ2MDryG5xfiCpGTHgjoNSd5NpCnifif5nlr2uTKkI7oi2ihEcD6e7N3XjGoQMC7acrlAdaxvITfT4xzZ7QWeTrKCWPyK2fRFwGgVrFuxT6/onWcC8EgCPShGu8nilXVz5RWuaM5TiiLqQwqTCKFgvUMKbDRNhXuhISBo+phlDcuT/Ky59FkoF3QXZhnAr+tMLA0JJwJ0kA4GBB0pQuT29hn8EbOEtROazV1/HkTx4pY0iC6yC/eKGxkgPj3hd4q1MOJHS4/UcjVbWrNvLYKn7QoNKe2/jzi/cmBMROMq87/11svRj8f7JS42IeVDP9cIOhI8/12+ICe1VpmtHCyC+AKNI5etBxpNCtE9yf+t4NWpb5F4IVnJdvJOIMOKarLQUIZ4WK4XOtQBxf/hfX/II1uqwymn02mEclZLD5T8z85etsD0vUFM6DTCw0B7SMLrM77GkjK0UyaZ2PARw6NIvdIxK6cgpoFnrnE1fIOLdGVDLQnsSeGVKTaniCGUPYeIfU2o437R8J18e9HVu/YSoskn3gEstE+XcmO0l8mrU9x6vo1dg2CMhMURP44BE6yTkxGJNCVkT04d5LJ9eCsJU/akf5j9wS7aFW9WTSkg5n7HpD2gRBFeLr2U9sKvHoVPCh3h5WO7uB6wUdcH0gKE+LfKhgkI5wbgx2b7GpgzAgRvRBeHdcx3lwySjxkSxrICJAfmqk9q6ASyfnNtMIk3AbmJpt4oxqzpSImBpc3mczNQKm8xVKG7/ZZwaYgfgTB3PSYHaIt6OWMMbRiGAMoH5CJMGwRaQ6rxTo8FzlXE4qQUeWBre70/5rJBkJQY2hqNbSfYk3LWjGvBuSWZm4GXYSjLAFh/EDE+7XGjFQGJSgkq+82xz9pKCd7004gNP4CE9xGKpeqpQq5CvDVLPo8vBsPRoC61KIsaTryqsR6Wi7yNqylGWzX4r1CjAUr4A8R2cymiR0fW+m0hLSJJRGukrya/FyD6FCjt6zNjAaRBQPlIpc1DGATbiMH1Z2X6NfkmX5AqWLZG2tiE9iTBKQtbhcl+Wqg2RRowbE46o9ZYHFJ6AUxVt9qNEL5EGzjA6nmyYnsbyZ6leLoqhZEcL2GZ0HY3fSRgfWfdanDse4YojQHiXXK0ZiQoutoGKDxlYdC1Dlzp2MpHSsYiA1UmR3TiS4ZMirqTOJl70sDGRIzKhK6eCiwxrAQQbThkpXKMgorBAF/h8/2AuGPnUkmKZ3NYY/5eT+x2s1guyOVZ4lMkc4ssXmskWk8X3RIo6cerTDUPDeH9BqFIuk4Ia1o99SdLUp1xa7jpRRkG3tu6UOqUiVDi/5cEmltShLDd0gPjiTrsW60ik1yMDKgwltjhVuAIEQwVyCM+Lj5+7UDl8hRiQ6IfRvq1tnHRFSgovBecsVGa/ElgaL0TZRiuTK3/B1mxPL6IodKrbk31lXeLLw4a/osYFGBzW1UlNDp7qCETTHBsGD+JawlAO4EUI5IUeuXM6jNJmooV59ybqy4nKNkMoDIknoLRo9OqgpsGVVubFPbRpacZ+wW5qbdC2bvkqhAnLN9/DP3jJfCjkxEhbBFIQijC1rsnvE2QdNuvF5YSdYqZ/CoeXPrvDTL/awoboAvNUUFopuXQ2ITJUXzlf/jKl7offxmWM5X2xs69icdMekVgQoWnMjKi0ue6rM8NTsmp8iD7kxeI6KTp8kecRCMAMYPh92Nwdz8LZyacDmv5E2s9JQF288XtlwqFiKWZoX2P1xnTi/MLv9hKq7OrdWHYbhlKCU5hCcnBV1O15SWQyvVzCRE9o2ywTLQ7OmcgtYyraqSlhuLjooRMFKeqTyy3fMqElVvlXJlFAWsbZuwQs1p5jUQVTTgOO2x/5F115qiDo93r4iPbbvrWNvQWZ+LuJvTLC7uIMzQ6K1hN9Jpvp+yZrSzZPNWt1hXB1vp9V2B9GTq7W2QKaV7oXHC5CX+V46iT5ZAHTvJ5WUA3gjjque6SRXcQdQu0VlB9Tn8VFPjJioU4CYfLw/bhnoGjDJAjVlpq2vRSeZ+s/q2YoUdmFjKOLnDVt+Hzc3Nlxfvvy46nHkh8SxQu9McrrtcvL3Me2cXyWvVNAOcA8Lc6s802RCxyhI7WXmmKzTuX4+AmPN2O/frpyprmVjqA1cCtS3+nuy2ihI2/U+x8inXvzraKRW+pBJcAvliVZ/78vnPfS5sfT8yjmpL8Yyj39CxLX/+TtOT1cjc3++2ZFcMGEoB7ncy6WxnJ01u3e4lrfvfoNXcLle86xOnWAN3tWL6KJxMYAVI4JPXtl19bCUdKzYaBqWVclxujiaGMkFG92t7WVNOw/7xO4UKx2EC7bmVvFFacg4iAA5gcVNud747H/9mq8Ymsr4gba9teTJGpnfvGEsWbktrMIwR04jzZMR94SoIh/szGRyxDb4dHc+ZZEZe4R4wfjcJSviChjuYbSLGFvvbqk8MLb3YCipgkoz0fEiInZl68g63lp5E+dpUeb5S66WSRwFSxtLuK8TH/GnfGcduADO6DmLDvow345e0Do9V9Jq5l4blNcC2mo7/XLz9XDyXZqThIBQLyrqMOssWnnsZUwFYclYA9NcFBUYCYR2cbBKcGSir2SNHjz8h4om/+EFpEyQJwX92ciS4+FuUSsD+AIoJNdBy2sAL/tqm0x9Uloq007n358xsWP+APq9KMyvWZiFiGMgcZs9dRJiV0o1lk0Q8kzYBhIVCtVSmpHNyF4Gb+BOFW0KRqP+B860c/m1+SbHJYGEahQmUY96O59fXgq5/j/OyGUO8f6Z1gTT03YYfA7uSxx+rjEPdE/otQJ3663NbXBSbLMCdcF+n0To5zoNwxOwOBv9cHwi51342DMJeeD18Mc3FFsQoHgH28GPhHXa4XrxZkSBDk6PETEGXRnz8ayQE2z3Aoi07ExEQRzxgQwjmUDWaAaRysKLYZBjWiA9KswXkiuKFJg0FDi+KHB5oiB7BIKJZmg8O1oT0x2xdoOV1T7BRL8t6oVBXDL2o+yjhDWDQmsxT7ZChbWg8UNuOcb6aDC670Qb7W4P1stIJm6rGLGx8TIMJnG0igH05MpmvR2zSnm+xZRCIU7gnYh/oWBcGnFjNhsFUim1kU3aIoS5YLhwZECJC20lLnd4W01JEOwjwTesua6PL7RTkxAggKeeDwZetgT4qQ9SLJm+4N2p4Fjktw/biOB3OBmVARRIbKjEE0/3NuWIUVzhATG+V9IZ1kFyyT+V6wDoNgC/LUhaqLd30go1zJvqhH9BuUMyRAXRKbbAVVjdhibO/emK7cqvUwrkWCwsHcagemxHbZn3PSXiPH0IzDX4212kGmjuQW3oDA21wcCJmhqHKb6rNm9Y3wWSsnUTVyjxNGRSqYgaTzKAakZ2pNpNxvuQD0a0UXYYLQdFFgRyF5jBInqJy2HgOH8/sDcZJ7HYUN2UBGqowIAqKGOKA3LydEAEMo2q/P2+KTD/gVVNpkfXSlIxow5OKsYtNmacsGBrnRqmOIPQH3VcsDBFKWGonCDJvD24Tnf/ofNzKdM+BdQxAvyvWi3FWo4Xskc03g4XWe2hJa1BIVgLcQeCBJl2ktDlwDpAu/IW1F21mIBV+PKU2uHfPtsy5keswCWteBcD9GsIVy2tlF5JbuzEYewWhhYYZAPSaJrksyTD2vFj2ROpnWmrTukAjzFyZN61flIQUGVgeEj3N/68PDYn2XZ1BlXCMnQhSpe5K/n+txXSYZdA+hhk2iJTeEFY17yBVh0xv0uPGF2pLy1LeDSFthk/eipvy5k0E8IC5bpxsLwRlu3JdB3AbRKdZFqhJ29i6vAl0AnKOXB+pXjEl5+LzqAnykFKKstX54DC1q8DZWuKw4cKj5Sw/dgw6Vfap1N4s6FnqjZE3WcZ3OiZ4jS8oWSuyvr4tqVYbS+sUtAkH7qBQ/RWG6STNFo22e8iHhJWfIsg77cvul8QcRtSJ8DZTM8AVJ0915JM5S6QO1OalkLmimQxUMZ1jl7Gt0HuLhL1iYapKp5X1dsXc07Mq7IJNFZgcrIdwa1NXm1uW5X53RzQ7wq5C6XC27ByziI+ItO7C1kE6kiO1+im/Auot/76ME363M7vqZq4fV/RZPtuhQSVgTxkLtXzjOozzbzxOGjrhgGSbWZTnmLL0QJ8OnHKrp/Yog8ucm/Iq7YJe2NOpXkp7CUz3bN/ZXHo6tspvEecJ5kWe5pve3utN1W+DiRzHCOku3vP0elPosZvjS77uKb0+oEHWpznmxc4P0jvQpgTqBizsNqGS0LoVxyzdUHropa3Qbuxgh2V9d4UPfrKkGxyBgnSaFtP+34KjzE7o0i5blyY8r5lpUd61WFrxz31OCd4JsjrZoWYP0ytxfkDWoz54V9NfVBdlfaAv0C48a4d9PG/9L7zz9hWfOn3x1yx/wwAYKAmgY/8cDU/ztwoDIsc+8t6rUaX31IO8g+nxIi/QnXtLDx69X+knjV7w7n758IgDUACA/10cLHT5f3HlR8KSI0+REmUqVKlRp0GTFm1GjJkwZcacBUtWrNmwZacBkhdZYaVVVlvDkRNnLjxfbzrMj/+OgYIECxH6aOXbRIgUJVqMWHHiJUiUJFmKLgA=) format('woff2');font-weight:700;font-style:normal;font-display:swap}";


  root.outerHTML =
    '<style>' + DSEG_FONT_CSS + DSEG_FONT_CSS +
    /* ===== 壳页样式特异性覆盖（v1 翻车根因防线）===== */
    'body.rc-app{display:block !important;height:auto !important;align-items:normal !important;' +
    'justify-content:normal !important;background:#131110;color:#e8e2d5;font:15px/1.5 system-ui,"Microsoft YaHei",sans-serif;' +
    'max-width:none !important;margin:0;padding:0 14px 0;-webkit-tap-highlight-color:transparent}' +
    'button,a,input,select{touch-action:manipulation}' +
    /* ===== 顶栏（主页框架第 1 行，照图）===== */
    '.rc-wrap{max-width:1060px;margin:0 auto}' +
    /* 顶栏置顶（2026-11-15 用户定案）：homebar/cfgbar 不随屏滚；负外延+同色底盖住
     * 滚动内容，z 压过列表行。主页本就 100vh 内滚（duo 内部滚），配置页长表单滚
     * 动时顶栏钉在视口顶。 */
    '.homebar,.cfgbar{position:sticky;top:0;z-index:20;background:#131110;' +
    'margin:0 -14px;padding-left:14px;padding-right:14px}' +
    /* ===== 自绘滚动条（全局细条；WebView/Chromium ::webkit 系）===== */
    '::-webkit-scrollbar{width:16px;height:16px}' +
    '::-webkit-scrollbar-track{background:transparent}' +
    '::-webkit-scrollbar-thumb{background:#3a352e;border-radius:8px;border:2px solid #131110}' +
    '::-webkit-scrollbar-thumb:hover{background:#d8a94e}' +
    '*{scrollbar-width:thin;scrollbar-color:#3a352e transparent}' +
    '*,*::before,*::after{box-sizing:border-box}' + /* 全局 border-box（IA 重构 2026-11-15：input width:100% 按
                                                      content-box 算宽+border/padding 外加=系统性溢出 26px
                                                      实锤；现代标准做法，一处修复全部输入框） */
    /* 左右 padding 必须交给负外延规则（行67 桌面14/行275 移动12）统一管理——
     * 此处禁用 padding 简写：曾写 padding:10px 2px 8px 后置覆盖了 14px=内容贴边 2px
     * （2026-11-15 用户「顶栏超出边界」实锤） */
    '.homebar{display:flex;align-items:center;gap:6px;padding-top:10px;padding-bottom:8px;flex-wrap:wrap}' +
    '.homebar .brand{font-size:17px;font-weight:bold;color:#d8a94e;white-space:nowrap;margin-right:8px}' +
    '.htabs{display:flex;gap:2px;flex:1;justify-content:center;flex-wrap:wrap}' +
    '.htabs button{background:transparent;border:none;border-radius:8px;padding:8px 14px;' +
    'font-size:14.5px;color:#b5ada1;cursor:pointer;font-weight:600;min-height:38px;position:relative}' +
    '.htabs button.on{color:#d8a94e}' +
    /* 高亮横线与页签同宽（2026-11-18 用户报「横线跟页签宽度不符」：旧 left/right:14px
     * 在移动端 padding 8px 下把线缩得比标签内容还窄 → 改为贴合按钮整宽） */
    '.htabs button.on:after{content:"";position:absolute;left:0;right:0;bottom:3px;height:2px;background:#d8a94e;border-radius:1px}' +
    '.devpill{display:inline-flex;align-items:center;background:#211d18;border:1px solid #3a352e;' +
    'border-radius:99px;padding:5px 12px;font-size:13px;color:#d8c9a8;cursor:pointer;white-space:nowrap}' +
    '.devpill:hover{border-color:#d8a94e88}' +
    '.pill{display:inline-flex;align-items:center;gap:6px;background:#211d18;border:1px solid #3a352e;' +
    'border-radius:99px;padding:4px 12px;font-size:12.5px;color:#b5ada1}' +
    '.pill b{color:#e8e2d5;font-weight:600}' +
    '.dot{width:9px;height:9px;border-radius:50%;background:#e07a6a;flex:none}' +
    '.dot.ok{background:#7ec97e;box-shadow:0 0 8px #7ec97e88}' +
    /* ===== 播放内容区（框架第 2 行）===== */
    '.hero{background:#1e1b17;border:1px solid #2e2a24;border-radius:16px;padding:0;overflow:hidden;position:relative}' +
    /* ===== 播放器卡片 D2：渐变海报头（2026-11-18 用户选定） ===== */
    '.heroBanner{height:64px;position:relative;' +
    'background:radial-gradient(90% 160% at 12% 0%,#f6d489 0%,#d8a94e 34%,#6f5522 72%,#241f17 100%)}' +
    '.heroBanner:after{content:"";position:absolute;inset:0;pointer-events:none;' +
    'background:linear-gradient(180deg,#0000 40%,#1e1b17 100%)}' +
    '.hbrand{position:absolute;left:14px;top:10px;display:flex;align-items:center;gap:7px;' +
    'color:#171310;font-weight:800;font-size:13px;letter-spacing:.04em;z-index:1}' +
    '.hinfo{position:absolute;right:10px;top:8px;z-index:1;font-size:10.5px;font-weight:600;' +
    'color:#f2e8d2;white-space:nowrap;max-width:62%;overflow:hidden;text-overflow:ellipsis;' +
    'text-align:right;background:rgba(20,16,12,.52);border:1px solid rgba(255,255,255,.10);' +
    'border-radius:999px;padding:3px 9px;line-height:1.25}' +
    '.hmark{width:22px;height:22px;border-radius:7px;background:#171310;color:#f0c46a;' +
    'display:flex;align-items:center;justify-content:center;font-size:12px}' +
    '.hbEq{position:static;margin-left:2px;transform:translateY(1px)}' +
    '.hbEq i{background:#1b160f}' +
    '.hbody{padding:2px 14px 10px;margin-top:-14px;position:relative;z-index:2}' +
    /* 收音机：大频率 + 四参数 2×2（频率下边缘与「降噪」行底对齐） */
    '.fmfreqrow{display:flex;align-items:flex-end;gap:12px;margin-top:8px}' +
    '.freqBig{background:none;border:none;padding:0;margin:0;cursor:pointer;font-family:inherit;' +
    'color:#f5eddc;font-size:44px;font-weight:800;line-height:1;display:inline-flex;' +
    'align-items:flex-end;gap:5px;flex:none}' +
    /* 数码管字体（DSEG7 Classic Bold，SIL OFL 1.1，5KB base64 内嵌）：只染数字/小数点 */
    '.freqBig .fnum{font-family:"DSEG7","Courier New",monospace;font-size:44px;font-weight:700;' +
    'letter-spacing:1px;line-height:1;display:inline-block}' +
    '.freqBig small{font-size:12px;color:#8d857a;font-weight:600;margin-bottom:5px}' +
    '.freqBig:active{color:#f0c46a}' +
    '.fmgrid{display:grid;grid-template-columns:auto auto;gap:4px 14px;margin-left:auto;flex:none;' +
    'align-content:center;align-self:flex-end;margin-bottom:1px}' +
    /* 关键：手机全局 button{min-height:40px} 会把四个参数格撑成 40px 高的透明按钮=中间大片空白 */
    '.fmgrid .minichip{font-size:11.5px;color:#b5ada1;text-align:left;padding:0;white-space:nowrap;' +
    'min-height:0;height:auto;line-height:1.35;border:none;background:transparent}' +
    '.fmgrid .minichip:active{color:#d8a94e}' +
    '.fmgrid .minichip b{margin-left:3px}' +
    '.hrow{display:flex;align-items:flex-end;gap:10px}' +
    '.htxt{flex:1;min-width:0}' +
    /* 播放进度条（播客/WebDAV；拖动定位） */
    '#seekRow{margin-top:12px}' +
    '.seekTrack{height:8px;border-radius:99px;background:#2c2721;position:relative;cursor:pointer;touch-action:none}' +
    '.seekBuf{position:absolute;left:0;top:0;bottom:0;width:0;border-radius:99px;background:#4a4238}' +
    '.seekFill{position:absolute;left:0;top:0;bottom:0;width:0;border-radius:99px;' +
    'background:linear-gradient(90deg,#c99a45,#f0c46a);box-shadow:0 0 10px #d8a94e44}' +
    '.seekThumb{position:absolute;left:0;top:50%;width:16px;height:16px;margin:-8px 0 0 -8px;' +
    'border-radius:50%;background:#f4e2b6;border:3px solid #d8a94e;box-shadow:0 0 12px #d8a94e66}' +
    '.seekTimes{display:flex;justify-content:space-between;margin-top:6px;font-size:11px;' +
    'color:#8d857a;font-variant-numeric:tabular-nums}' +
    /* 音量紧凑一行（V1）+ 睡眠胶囊/下拉 */
    '.volrow2{display:flex;align-items:center;gap:8px;margin-top:10px;padding-top:10px;' +
    'border-top:1px solid #2b261f;position:relative}' +
    '.volic{font-size:13px;color:#8d857a;flex:none}' +
    '.volrow2 input[type=range]{flex:1;height:22px}' +
    '.volrow2 .volval{font-size:13px;font-weight:700;color:#cbbd9f;width:22px;text-align:right;' +
    'flex:none;font-variant-numeric:tabular-nums}' +
    '.sleepchip{display:inline-flex;align-items:center;gap:3px;background:#241f19;border:1px solid #3a3229;' +
    'border-radius:99px;color:#cbbd9f;padding:4px 9px;font-size:11.5px;flex:none;cursor:pointer;' +
    'font-family:inherit;white-space:nowrap}' +
    '.sleepchip.on{color:#d8a94e;border-color:#d8a94e66}' +
    '.sleepMenu{position:absolute;right:0;bottom:100%;margin-bottom:6px;z-index:6;background:#26221c;' +
    'border:1px solid #3a352e;border-radius:12px;padding:5px;width:126px;box-shadow:0 10px 26px #000b}' +
    '.sleepMenu button{display:block;width:100%;text-align:left;background:transparent;border:none;' +
    'color:#e8e2d5;font-size:12.5px;padding:7px 9px;border-radius:8px;font-family:inherit}' +
    '.sleepMenu button:active{background:#d8a94e;color:#111}' +
    '.hero-top{display:flex;align-items:center;gap:10px}' +
    '.minichip{background:transparent;color:#b5ada1;border:none;border-radius:0;' +
    'padding:0 2px;font-size:11.5px;cursor:pointer;font-family:inherit}' +
    '.minichip b{color:#d8a94e;margin-left:2px}' +
    '.minichip:active{color:#d8a94e}' +
    /* 模式切换 chips（收音机控制行：图标+文字圆角矩形——上一台/下一台随模式变语义）。
     * 2026-11-18 用户报障「上一台/下一台被挤换行」：定宽 58 + 两个导航钮在 360px
     * 视口下总宽 321>312 → 换行。改**可伸缩等宽**（flex:1 1 0 + min-width:0）：
     * 三个 chip 均分剩余宽度、导航钮固定，单行恒成立（374/360/320 全档不换行）。 */
    '.mchip{background:#26221c;color:#b5ada1;border:1px solid #3a352e;border-radius:10px;' +
    'padding:5px 2px;font-size:12px;line-height:1;display:inline-flex;align-items:center;justify-content:center;gap:3px;' +
    'flex:1 1 0;min-width:0;max-width:88px;width:auto;overflow:hidden;cursor:pointer;font-family:inherit;white-space:nowrap}' + /* max-width：桌面/平板下不被 flex 拉成巨型长条 */
    '.mchip .mi{font-size:14px;line-height:1}' +
    '.mchip.on{background:#d8a94e;color:#141210;border-color:#d8a94e;font-weight:bold}' +
    /* 分段 Tab 签（搜索/手动/电台同一外框三段；段间 1px 分隔，激活段金色填充）
     * 2026-11-18 用户定案：段内留白收紧、整组按内容宽度（不再拉伸）=标签间距更近、省空间 */
    '.segctl{display:inline-flex;flex:0 0 auto;min-width:0;overflow:hidden;background:#26221c;' +
    'border:1px solid #3a352e;border-radius:10px}' +
    '.segctl .mchip{width:auto;max-width:none;flex:0 0 auto;min-width:0;border:none;border-radius:0;' +
    'border-right:1px solid #3a352e;background:transparent;padding:4px 3px;gap:2px}' +
    '.segctl .mchip:last-child{border-right:none}' +
    '.segctl .mchip.on{background:#d8a94e;color:#141210;border-color:transparent}' +
    '.segctl .mchip .mi{font-size:13px}' +
    /* fmCtl 行硬约束单行：chips 可伸缩、导航钮固定尺寸（原 390px/334 预算口径废止） */
    '#fmCtl .frow{flex-wrap:nowrap}' +
    /* 用户定案（2026-11-18）：搜索/上一台/下一台这一行整体下移 2px，上方频率/参数不动
     *（直接改子行 margin：父级 margin-top 会与 .frow 的 margin-top 折叠，实测无效） */
    '#fmCtl .frow{margin-top:10px}' +
    '#fmCtl .frow>button:not(.mchip){flex:0 0 auto;padding:5px 6px;font-size:12px;white-space:nowrap}' +
    /* 宽屏余量：导航钮靠右（原 .grow 占位职责；窄屏无余量时该规则无效果） */
    '#fmCtl #fsPrev{margin-left:auto}' +
    '.hero-src{display:inline-flex;align-items:center;gap:8px;background:#26221c;border:1px solid #3a352e;' +
    'border-radius:99px;padding:5px 14px;font-size:13.5px;color:#d8c9a8}' +
    '.grow{flex:1}' +
    '.ppbtn{width:56px;height:56px;min-width:56px;border-radius:50%;border:none;cursor:pointer;flex:none;' +
    'background:linear-gradient(160deg,#f2c96f,#d8a94e);color:#15120e;font-size:22px;font-weight:700;' +
    'box-shadow:0 8px 20px #d8a94e3d,inset 0 1px 0 #ffffff66}' +
    '.ppbtn:active{background:#f0c46a}' +
    '.ppbtn.hide{display:none}' +
    '.eq{display:inline-flex;align-items:flex-end;gap:2.5px;height:16px}' +
    '.eq i{width:3.5px;background:#d8a94e;border-radius:2px;animation:eq 1s ease-in-out infinite}' +
    '.eq i:nth-child(1){height:60%;animation-delay:-.3s}.eq i:nth-child(2){height:100%;animation-delay:-.15s}.eq i:nth-child(3){height:45%}' +
    '.eq.off i{animation:none;height:30%;background:#5a534a}' +
    '@keyframes eq{0%,100%{transform:scaleY(.4)}50%{transform:scaleY(1)}}' +
    '.hero-main{font-size:25px;font-weight:800;color:#f5eddc;margin:2px 0 2px;line-height:1.18;' +
    'overflow:hidden;text-overflow:ellipsis;white-space:nowrap}' +
    '.hero-nmrow{display:flex;align-items:center;gap:6px;min-width:0;max-width:100%}' +
    '.hero-nmrow .hero-main{flex:0 1 auto;min-width:0}' +
    '.hero-edit{flex:none;width:26px;height:26px;border-radius:8px;background:#26221c;' +
    'border:1px solid #3a352e;color:#d8a94e;font-size:14px;line-height:1;cursor:pointer;' +
    'padding:0;min-height:0}' +
    '.hero-edit:active{background:#d8a94e;color:#141210}' +
    '.hero-sub{font-size:11.5px;color:#8d857a;min-height:16px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}' +
    '.volrow{display:flex;align-items:center;gap:10px;margin-top:14px;padding-top:12px;border-top:1px solid #2e2a24}' +
    '.volbtn{min-width:40px;height:40px;border-radius:10px;background:#26221c;border:1px solid #3a352e;color:#e8e2d5;' +
    'font-size:17px;cursor:pointer;flex:none;padding:0 10px}' +
    '.volbtn:active{background:#d8a94e;color:#111}' +
    '.volval{font-size:19px;font-weight:bold;color:#d8a94e;width:34px;text-align:right;flex:none}' +
    'input[type=range]{flex:1;accent-color:#d8a94e;height:26px;cursor:pointer}' +
    /* ===== 睡眠定时行（并入播放卡内部，用户定案 2026-11-14）===== */
    '.sleeprow{display:flex;align-items:center;gap:6px;margin-top:12px;padding-top:12px;' +
    'border-top:1px solid #2e2a24;flex-wrap:wrap}' +
    '.sleeprow .lbl{font-size:13px;color:#b5ada1;margin-right:auto}' +
    '.sleeprow button{background:#26221c;color:#e8e2d5;border:1px solid #3a352e;border-radius:9px;' +
    'padding:7px 13px;font-size:13px;cursor:pointer;min-height:36px}' +
    '.sleeprow button:active{background:#d8a94e;color:#111}' +
    /* ===== Tab 行（下移至双列区上方，用户批图 2026-11-14）===== */
    '.htabsrow{display:flex;justify-content:center;margin:10px 0 2px}' +
    /* ===== 独立配置页（IA 重排 2026-11-14）===== */
    '.cfgbtn{background:#26221c;color:#d8c9a8;border:1px solid #3a352e;border-radius:99px;' +
    'padding:5px 12px;font-size:14px;cursor:pointer;min-height:34px;line-height:1;font-family:inherit}' +
    '.cfgbtn:hover{border-color:#d8a94e88}' +
    /* 配置页顶栏设备信息（次要信息小字体，用户定案 2026-11-15） */
    '.cfgtitleinfo{font-size:11px;color:#8d857a;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;margin-right:8px}' +
    '.cfgbar{display:flex;align-items:center;gap:8px;padding-top:10px;padding-bottom:8px}' + /* 左右同 homebar：负外延规则统一管理 */
    '.minibar{display:flex;align-items:center;gap:12px;background:#1e1b17;border:1px solid #2e2a24;' +
    'border-radius:14px;padding:12px 16px;margin:6px 0 10px}' +
    '.minibar .mbmain{flex:1;min-width:0}' +
    '.minibar .mname{font-size:16px;font-weight:700;color:#f0e7d2;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}' +
    '.minibar .msub{font-size:12px;color:#8d857a;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}' +
    '#cfgPane{max-width:760px;margin:0 auto;width:100%}' +
    /* ===== 双列区（框架第 4 行，照图）===== */
    '.duo{display:grid;grid-template-columns:240px minmax(0,1fr);gap:12px;align-items:start}' +
    /* 主页固定头布局：homebar/播放卡/睡眠条固定，仅 duo 内容滚动（用户 2026-11-13 定案） */
    '#scrHome.rc-wrap{height:100vh;height:100dvh;display:flex;flex-direction:column;overflow:hidden;' +
    'padding:0 2px 6px;margin:0 auto}' +
    '#scrHome .homebar,#scrHome .hero,#scrHome .htabsrow{flex:none}' +
    '#scrHome .duo{flex:1;min-height:0;align-items:stretch}' +
    '#scrHome #leftCard{display:flex;flex-direction:column;min-height:0;overflow:hidden}' +
    '#scrHome #leftScroll{flex:1;min-height:0;overflow-y:auto}' +
    '#scrHome #rightCard{display:flex;flex-direction:column;min-height:0;overflow:hidden}' +
    '#scrHome .rows{flex:1;min-height:0}' +
    '#scrHome .more{flex:none}' +
    '#cfgPane{flex:1;min-height:0;overflow-y:auto}' +
    '.duo.duo1{grid-template-columns:minmax(0,1fr) !important}' +
    '.listcard{background:#1e1b17;border:1px solid #2e2a24;border-radius:14px;padding:12px}' +
    '.lsec{display:flex;align-items:center;gap:7px;font-size:12.5px;font-weight:700;color:#d8a94e;' +
    'letter-spacing:1px;margin:12px 0 6px;padding:5px 9px;background:#262115;border-radius:7px;' +
    'border-left:3px solid #d8a94e}' +
    '.lsec:first-child{margin-top:0}' +
    /* 左列分组折叠（用户定案 2026-11-14）：组头可点展开/收起，▾/▸ 指示随态 */
    '.lsec{cursor:pointer;user-select:none;justify-content:space-between}' +
    '.lsec .cv{color:#8d857a;font-size:10px;flex:none}' +
    /* 配置页节目清单：波段折叠头（自管 ▸/▾，不复用 lsec 的 applyFolds） */
    '.pband{display:flex;align-items:center;gap:8px;background:#262115;border-left:3px solid #d8a94e;' +
    'border-radius:7px;padding:8px 10px;margin:8px 0 6px;cursor:pointer;font-size:13px}' +
    '.pband .cv{flex:none;color:#8d857a;font-size:10px;width:10px}' +
    '.pband .nm1{flex:1;min-width:0;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;color:#e8e2d5;font-weight:600}' +
    '.pband .cnt{flex:none;color:#8d857a;font-size:11.5px}' +
    '.prow{margin-left:14px}' +
    '.lrow{display:block;position:relative;width:100%;text-align:left;background:transparent;border:none;border-radius:9px;' +
    'padding:9px 12px;font-size:14px;color:#e8e2d5;cursor:pointer;min-height:40px;' +
    'overflow:hidden;text-overflow:ellipsis;white-space:nowrap}' +
    '.lrow:hover{background:#26221c}' +
    '.lrow.on{color:#d8a94e;font-weight:bold;background:transparent;' +
    'box-shadow:none;border-radius:0}' +
    '.lrow.on:after{content:"";position:absolute;left:12px;right:12px;bottom:4px;' +
    'height:2px;background:#d8a94e;border-radius:1px}' + /* 选中效果统一改主题色下横线
                                                          * （2026-11-15 用户定案：原金左条+底块
                                                          * 与分组抬头同款难区分；cfgNav=cnav-on 同款） */
    /* 配置页左列（cfgNav）选中样式（2026-11-15 用户定案）：与分组抬头（金左条+底块）
     * 区分——主题高亮色下横线+亮金字，无底色块。独立类不影响主页左列。 */
    '.lrow.cnav-on{color:#d8a94e;font-weight:bold;background:transparent;' +
    'box-shadow:none;border-radius:0}' +
    '.lrow.cnav-on:after{content:"";position:absolute;left:12px;right:12px;bottom:4px;' +
    'height:2px;background:#d8a94e;border-radius:1px}' +
    '.lrow .cnt{color:#8d857a;font-size:12px;margin-left:6px}' +
    '.lrow .cnt.inln{display:inline;margin-left:5px;font-size:11px;white-space:nowrap}' + /* 频段行中文名内联（对位移动端 cnt block 规则）+ 自身不断行 */
    /* 频段行统一两行（用户定案三轮）：lrow 作用域下的 nm2 纵列（strow 的 nm2 规则不覆盖 lrow） */
    '.lrow .nm2{display:flex;flex-direction:column;gap:2px}' +
    '.lrow .nm1{overflow:hidden;text-overflow:ellipsis;white-space:nowrap}' +
    '.rhead{font-size:14px;font-weight:600;color:#d8a94e;padding:2px 4px 10px;border-bottom:1px solid #2e2a24;' +
    'margin-bottom:8px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}' +
    /* WebDav 行内转圈（纯 CSS 圆环；用户定案 2026-11-14：转在左列被点击的行上，
     * 图标贴行右侧+垂直居中——行结构 class 化，文字 flex:1 撑开、图标 flex:none） */
    '.lrowwd{display:flex !important;align-items:center;gap:6px}' +
    '.lrowwd .t{flex:1;min-width:0;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;text-align:left}' +
    '.lrowwd .wdspin{width:13px;height:13px;flex:none;border:2px solid #45403a;border-top-color:#d8a94e;' +
    'border-radius:50%;display:inline-block;animation:wdspin .8s linear infinite}' +
    '@keyframes wdspin{to{transform:rotate(360deg)}}' +
    '.rows{display:flex;flex-direction:column;gap:7px;overflow-y:auto}' +
    '.strow{display:flex;align-items:center;gap:10px;background:#1a1714;border:1px solid #2e2a24;' +
    'border-radius:11px;padding:10px 14px;cursor:pointer;font-size:14.5px;min-height:44px}' +
    '.strow:hover{border-color:#d8a94e88}' +
    '.strow.play{border-color:#d8a94e;background:#262115}' +
    '.strow .nm{flex:1;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}' +
    /* FM 预置行两行堆叠（用户定案 2026-11-14：频率放台名下方）——nm2 纵列容器，
     * nm1 台名行省略号，fsub 弱化频率副行 */
    '.strow .nm2{flex:1;min-width:0;display:flex;flex-direction:column;gap:2px}' +
    '.strow .nm1{overflow:hidden;text-overflow:ellipsis;white-space:nowrap}' +
    '.strow .fsub{font-size:11px;color:#8d857a}' +
    '.lrow .fsub{font-size:11px;color:#8d857a;white-space:nowrap}' + /* 频段行范围副行（不换行） */
    '.strow .go{color:#8d857a;font-size:12px;flex:none}' +
    /* 配置页二期编辑钮（行内小方钮；✏/🗑/▲▼） */
    '.ncbtn{background:#26221c;border:1px solid #3a352e;border-radius:7px;color:#b5ada1;' +
    'font-size:12px;padding:3px 7px;margin-left:4px;cursor:pointer;font-family:inherit}' +
    '.ncbtn:active{background:#d8a94e;color:#111}' +
    '.strow.play .go{color:#d8a94e}' +
    '.more{margin-top:10px;text-align:center}' +
    '.more button{padding:8px 22px;font-size:13px;color:#b5ada1}' +
    /* ===== 发现屏（照图：圆形节点）===== */
    '.devhero{padding:34px 2px 6px;text-align:center}' +
    '.devhero .t{font-size:30px;font-weight:800;color:#f0e7d2}' +
    '.devhero .s{font-size:13px;color:#8d857a;margin-top:6px}' +
    '.scanbtn{width:100%;max-width:420px;min-height:54px;border-radius:14px;background:#d8a94e;color:#141210;' +
    'font-size:16px;font-weight:bold;border:none;cursor:pointer;margin:20px auto 4px;display:block}' +
    '.scanbtn:disabled{opacity:.6}' +
    '.scanbtn.scanning{background:#26221c;color:#d8a94e;border:1px solid #3a352e}' +
    '.circles{display:flex;flex-wrap:wrap;gap:18px;justify-content:center;padding:18px 0 8px;min-height:80px}' +
    '.circ{width:132px;height:132px;border-radius:50%;border:2px solid #3a352e;background:#1a1714;' +
    'display:flex;flex-direction:column;align-items:center;justify-content:center;gap:3px;' +
    'cursor:pointer;animation:cardin .3s ease;text-align:center;padding:10px}' +
    '.circ:hover{border-color:#d8a94e}' +
    '.circ.off{border-style:dashed;opacity:.5}' +
    '.circ .n{font-size:13.5px;font-weight:600;color:#f0e7d2;line-height:1.25;word-break:break-all}' +
    '.circ .m{font-size:11px;color:#8d857a;line-height:1.25;white-space:nowrap}' +
    /* 状态文字独立一行（IP·在线 拼一行会被 132px 圆卡挤成断行）；绿色「在线」即状态徽标
     * （2026-11-17 用户定案：去掉圆点，只保留文字色——绿点与卡片气质不协调） */
    '.circ .st{font-weight:600}' +
    '.circ .st.on{color:#7ec97e}' +
    '.circ .st.off{color:#8d857a}' +
    '.circ .st.chk{color:#d8a94e}' +
    '.circ .ic{font-size:22px}' +
    '@keyframes cardin{from{opacity:0;transform:scale(.92)}to{opacity:1;transform:none}}' +
    '.devfoot{max-width:520px;margin:0 auto}' +
    /* ===== 通用 ===== */
    'button{background:#26221c;color:#e8e2d5;border:1px solid #3a352e;border-radius:10px;' +
    'padding:9px 14px;font-size:14px;cursor:pointer;font-family:inherit}' +
    'button:hover{border-color:#d8a94e66}' +
    'button:active{background:#d8a94e;color:#111}' +
    'button.pri{background:#d8a94e;color:#141210;font-weight:bold;border-color:#d8a94e}' +
    /* 保存钮 dirty 门控的「灰态」：不用 disabled 属性（disabled 不派发 click，
     * 用户点了毫无反馈——2026-11-15 用户报「保存没有任何反馈」根因），改用 .dis
     * 灰显 + cfgSaveSub 入口显式提示「没有需要保存的修改」。可点（cursor:pointer）
     * 才能让用户拿到回执。 */
    'button.dis{opacity:.55;cursor:pointer}' +
    '#cfgSub textarea:disabled{opacity:.5}' +
    '#cfgMsg{min-height:18px}' +
    'input[type=text],input[type=number],input[type=password]{background:#141210;color:#e8e2d5;border:1px solid #3a352e;' +
    'border-radius:10px;padding:9px 12px;font-size:14px;font-family:inherit}' +
    'input:focus,select:focus{outline:none;border-color:#d8a94e}' +
    '.frow{display:flex;gap:8px;align-items:center;flex-wrap:wrap;margin-top:8px}' +
    /* 备份与重启三键：短标签 + 紧凑高度，一行放下（2026-11-19 用户定案） */
    '.rbrow{flex-wrap:nowrap;gap:6px}' +
    '.rbrow button{padding:6px 10px;min-height:0;height:30px;font-size:12.5px;white-space:nowrap}' +
    '.sec{font-size:12.5px;color:#8d857a;letter-spacing:1px;margin:0 0 8px}' +
    '.card{background:#1e1b17;border:1px solid #2e2a24;border-radius:14px;padding:14px;margin-top:12px}' +
    '.toast{position:fixed;bottom:22px;left:50%;transform:translateX(-50%);background:#2e2a24;' +
    'border:1px solid #45403a;color:#e8e2d5;padding:9px 18px;border-radius:12px;font-size:13.5px;' +
    'display:none;z-index:9;max-width:90%;box-shadow:0 4px 18px #000a}' +
    '.hide{display:none !important}' +
    /* ===== 移动端（<720：双列并排保持——左=分类窄列，右=列表；触控目标缩而不删）===== */
    '@media(max-width:719px){' +
    'body.rc-app{padding:0 8px 0}' +
    /* 移动端负外延与 body padding(8px) 严格同构闭合：内容距视口 8px=hero 卡边距（视觉一致）；
     * 图1「顶栏超边」真凶是桌面断点 padding 简写覆盖（已修，见 homebar 注） */
    '.homebar,.cfgbar{margin:0 -8px;padding-left:8px;padding-right:8px}' +
    '.homebar{flex-wrap:wrap}' +
    '.homebar .brand{font-size:16px}' +
    '.devpill{margin-left:auto}' +
    '.htabs{flex-basis:100%;justify-content:space-around;gap:0}' +
    '.htabsrow{margin:6px 0 0}' +
    '.duo{grid-template-columns:35% minmax(0,1fr);gap:8px}' +
    '.listcard{padding:8px}' +
    '.lsec{margin:10px 0 6px}' +
    '.lrow{padding:7px 8px;min-height:34px;font-size:13.5px;border-radius:8px;white-space:normal;line-height:1.3}' +
    /* 选中下横线与文字左缘对齐（2026-11-17 用户报障）：桌面 .lrow padding 12px=线 12px 对齐；
     * 移动端 padding 8px 而线仍 12px → 内缩 4px 不对齐。两处选中态（主页 lrow.on / 配置页
     * cnav-on）同款，统一跟 padding 走 */
    '.lrow.on:after,.lrow.cnav-on:after{left:8px;right:8px}' +
    /* 数量徽标保持与名称同行（2026-11-15 用户定案：窄屏下空间足够，不许掉行；
     * 频段行两行设计走 .nm2 纵列结构与此无关） */
    '.lrow .cnt{font-size:11px}' +
    '.rhead{font-size:13px;padding-bottom:7px}' +
    '.strow{padding:8px 10px;min-height:40px;font-size:13px;border-radius:10px}' +
    '.strow .go{display:none}' + /* 窄列下「播放」字样收起，留点击区 */
    '.hero-main{font-size:23px}' +
    '.hero{padding:0}' +
    '.freqBig{font-size:38px}' +
    '.freqBig .fnum{font-size:38px}' +
    '.sleeprow{margin-top:9px;padding-top:9px}' +
    '.sleeprow button{padding:6px 10px;font-size:12.5px;min-height:34px}' +
    '.htabs button{padding:8px 8px;font-size:13px}' +
    'button{padding:9px 11px;min-height:40px}' +
    '}' +
    /* 极窄屏（≤360）fmCtl 再收一档：三 chip + 两导航钮仍单行（320 视口最坏 254<272 预算） */
    '@media(max-width:360px){' +
    '#fmCtl .mchip{font-size:11.5px;gap:2px}' +
    '#fmCtl .frow>button:not(.mchip){font-size:11.5px;padding:5px 4px}' +
    '}' +
    /* ===== 频率直输浮窗（2.26.34 后追加，2026-11-15 用户立项）：
     * FM 源时 hero 副行频率段可点（KiwiSDR 点频率同源逻辑）→ 数字键盘浮窗直输。
     * 行业模式：Kenwood DIRECT 十键直入 / KiwiSDR 点频率弹框 / 计算器式左移填充。
     * 默认布局=居中键盘（候选A）；.fe-sheet=底部抽屉（候选B），出图期切换用 */
    '.hfreq{background:none;border:1px solid #3a352e;border-radius:8px;color:#d8a94e;' +
    'padding:2px 9px;font-size:13px;cursor:pointer;margin-right:2px}' +
    '.hfreq:hover{border-color:#d8a94e88}' +
    '.fe-wrap{position:fixed;inset:0;background:#000c;z-index:60;display:flex;' +
    'align-items:center;justify-content:center}' +
    '.fe-box{background:#1e1b17;border:1px solid #3a352e;border-radius:12px;padding:13px;width:264px}' +
    '.fe-head{display:flex;justify-content:space-between;align-items:center;margin-bottom:7px}' +
    '.fe-title{font-size:13px;color:#8d857a}' +
    '.fe-x{background:none;border:none;color:#8d857a;font-size:17px;cursor:pointer;padding:2px 8px;min-height:0}' +
    '.fe-slot-row{display:flex;justify-content:center;align-items:baseline;gap:2px;background:#141210;' +
    'border-radius:8px;padding:6px 0;margin-bottom:7px;min-height:46px}' +
    '.fe-d{font-size:31px;font-weight:bold;color:#e8e2d5;font-family:ui-monospace,Menlo,monospace}' +
    '.fe-d.fe-empty{color:#565049}' +
    '.fe-u-lbl{font-size:14px;color:#8d857a;margin-left:7px}' +
    '.fe-pad{display:grid;grid-template-columns:repeat(4,1fr);gap:6px}' +
    '.fe-k{background:#26221c;color:#e8e2d5;border:1px solid #3a352e;border-radius:8px;' +
    'font-size:19px;padding:8px 0;cursor:pointer;min-height:44px}' +
    '.fe-k:active{background:#d8a94e;color:#141210}' +
    '.fe-f{background:#26221c;color:#b5ada1;border:1px solid #3a352e;border-radius:8px;' +
    'font-size:13px;font-weight:600;cursor:pointer;min-height:44px}' +
    '.fe-f:active{background:#d8a94e;color:#141210}' +
    '.fe-f-on{color:#d8a94e;border-color:#d8a94e88}' +
    '.fe-ok{color:#7ec97e;border-color:#7ec97e44;font-size:14px}' +
    '.fe-bs{color:#d8a94e}' +
    '.fe-units{display:flex;gap:4px}' +
    '.fe-u{background:#26221c;color:#8d857a;border:1px solid #3a352e;border-radius:99px;' +
    'padding:3px 10px;font-size:12px;cursor:pointer;min-height:0;font-weight:600}' +
    '.fe-u-on{color:#141210;background:#d8a94e;border-color:#d8a94e}' +
    '.fe-u-lbl{font-size:13px;color:#8d857a;margin-left:6px}' +
    '.fe-wrap.fe-sheet{align-items:flex-end}' +
    '.fe-wrap.fe-sheet .fe-box{width:100%;max-width:340px;border-radius:12px 12px 0 0;' +
    'border-bottom:none;padding-bottom:20px}' +
    /* 频率改名弹窗（复用 fe-wrap 暗底/描边；输入框走系统键盘） */
    '.rn-box{width:300px}' +
    '.rn-input{width:100%;box-sizing:border-box;background:#141210;color:#f0e7d2;' +
    'border:1px solid #3a352e;border-radius:8px;padding:10px 11px;font-size:16px;' +
    'font-family:inherit;outline:none}' +
    '.rn-input:focus{border-color:#d8a94e88}' +
    '.rn-meta{display:flex;justify-content:space-between;gap:8px;margin:6px 1px 10px;' +
    'font-size:11px;color:#8d857a;min-height:14px}' +
    '.rn-meta #rnHint{text-align:right;flex:1;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}' +
    '.rn-note{font-size:10.5px;color:#8d857a;line-height:1.35;margin:0 1px 10px}' +
    '.rn-actions{display:flex;align-items:center;gap:6px}' +
    '.rn-actions button{background:#26221c;color:#e8e2d5;border:1px solid #3a352e;border-radius:8px;' +
    'padding:7px 12px;font-size:13px;cursor:pointer;min-height:34px;font-family:inherit}' +
    '.rn-actions button.pri{color:#141210;background:#d8a94e;border-color:#d8a94e;font-weight:700}' +
    '.rn-actions button:disabled{opacity:.5;cursor:default}' +
    '.rn-actions .rn-clear{color:#e07a6a;border-color:#5a3a34;padding:7px 9px}' +
    /* ===== 网站解析结果弹窗（2026-12-01 用户定案）：左=源清单（类别名+URL+逐源状态），
     * 右=选中源节目列表；进度/结果/下发全在弹窗闭环 ===== */
    '.pp-box{width:min(600px,94vw);max-height:88vh;display:flex;flex-direction:column}' +
    '.pp-cols{display:flex;gap:8px;min-height:0;flex:1;margin-top:4px}' +
    '.pp-left{flex:0 0 44%;min-width:0;background:#141210;border:1px solid #2e2a24;' +
    'border-radius:8px;overflow-y:auto;max-height:56vh}' +
    '.pp-right{flex:1;min-width:0;background:#141210;border:1px solid #2e2a24;' +
    'border-radius:8px;overflow-y:auto;max-height:56vh}' +
    '.pp-src{padding:8px 9px;border-bottom:1px solid #26221c;cursor:pointer;line-height:1.35}' +
    '.pp-src.on{background:#26221c}' +
    '.pp-src .pp-t{font-size:12.5px;color:#e8e2d5;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}' +
    '.pp-src .pp-u{font-size:10.5px;color:#8d857a;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}' +
    '.pp-src .pp-st{font-size:11px;margin-right:5px}' +
    /* 每源节目数=独立行（2026-12-01 用户定案：与标题同行会被长标题省略号吞掉） */
    '.pp-n{font-size:11px;color:#d8a94e;margin-top:2px;letter-spacing:.3px}' +
    '.pp-n.bad{color:#e07a6a}.pp-n.run{color:#8d857a}' +
    '.pp-sum{position:sticky;top:0;background:#141210;padding:7px 9px;font-size:11.5px;' +
    'color:#d8a94e;border-bottom:1px solid #26221c;z-index:1;letter-spacing:.5px}' +
    '.pp-st.ok{color:#7ec97e}.pp-st.bad{color:#e07a6a}.pp-st.run{color:#d8a94e}' +
    '.pp-ep{display:flex;justify-content:space-between;gap:8px;padding:6px 9px;' +
    'border-bottom:1px solid #1e1b17;font-size:12px;color:#d8ccb4}' +
    '.pp-ep .pp-d{color:#8d857a;flex:0 0 auto;font-size:11px}' +
    '.pp-empty{padding:14px 10px;font-size:12px;color:#8d857a;line-height:1.5}' +
    '.pp-foot{display:flex;align-items:center;gap:8px;margin-top:9px;min-height:34px}' +
    '.pp-foot button{background:#26221c;color:#e8e2d5;border:1px solid #3a352e;border-radius:8px;' +
    'padding:7px 12px;font-size:13px;cursor:pointer;min-height:34px;font-family:inherit}' +
    '.pp-foot button.pri{color:#141210;background:#d8a94e;border-color:#d8a94e;font-weight:700}' +
    '.pp-foot button:disabled{opacity:.5;cursor:default}' +
    '.pp-msg{flex:1;font-size:11.5px;color:#8d857a;overflow:hidden;text-overflow:ellipsis;' +
    'white-space:nowrap;text-align:left}' +
    '.pp-msg.err{color:#e07a6a}' +
    '.pp-bar{height:5px;background:#141210;border-radius:3px;margin-top:7px;overflow:hidden}' +
    '.pp-bar>i{display:block;height:100%;background:#d8a94e;border-radius:3px;width:0%;' +
    'transition:width .3s}' +
    '.rn-actions .rn-sp{flex:1}' +
    '</style>' +

    /* ================= 屏1：设备发现 ================= */
    '<div id="scrDev">' +
    '<div class="devhero"><div class="t">发现设备</div>' +
    '<div class="s">扫描同一 WiFi 下的 MyRadio 收音机，点选进入控制</div></div>' +
    '<button class="scanbtn" id="btnScan"><span id="scanTxt">扫描局域网设备</span></button>' +
    '<div class="circles" id="circles"></div>' +
    '<div class="devfoot"><div class="card"><div class="sec">手动添加（输入设备 IP）</div>' +
    '<div class="frow"><input type="text" id="manIp" placeholder="192.168.x.x" style="flex:1;min-width:150px">' +
    '<button class="pri" id="btnMan">进入</button></div>' +
    '<div class="sec" style="margin-top:10px">设备端开关：设置 → 设备参数 → 远程控制（开启后才会被扫描到）</div></div></div>' +
    '</div>' +

    /* ================= 屏2：主页（照图框架） ================= */
    '<div id="scrHome" class="rc-wrap" style="display:none">' +
    '<div class="homebar">' +
    '<span class="brand">MyRadio 遥控</span>' +
    '<span class="grow"></span>' +
    '<span class="devpill" id="devPill" title="返回设备列表">&lt;<b id="devNameTop">设备</b></span>' +
    '<button class="cfgbtn" id="btnCfg" title="设备配置">⚙</button>' +
    '</div>' +
    /* ================= 播放器卡片（D2 渐变海报头；线框布局 2026-11-18） =================
     * 线框定案：顶行=品牌 + 右侧状态（FM=立体声/RSSI/SNR；网收=编码·码率）；
     * FM=标题 → 大频率+四参数 2×2 → 模式组/上一台下一台 → 分隔线 → 音量/睡眠；
     * 网收=标题+副行+大播放键 → 进度条+时间 → 分隔线 → 音量/睡眠。 */
    '<div class="hero" id="heroCard">' +
    '<div class="heroBanner">' +
    '<div class="hbrand"><span class="hmark">📻</span>MYRADIO' +
    '<span class="eq off hbEq" id="eq"><i></i><i></i><i></i></span></div>' +
    '<div class="hinfo" id="hinfoTxt"></div>' +
    '</div>' +
    '<div class="hbody">' +
    '<div class="hrow">' +
    '<div class="htxt">' +
    '<div class="hero-nmrow"><div class="hero-main" id="mainTxt">连接设备中…</div>' +
    '<button class="hero-edit" id="fmRename" title="给当前频率改名" style="display:none">✎</button></div>' +
    '<div class="hero-sub" id="subTxt">正在读取设备状态（设备忙时会稍慢）</div>' +
    '</div>' +
    '<button class="ppbtn hide" id="btnPP">⏸</button>' +
    '</div>' +
    /* 收音机：大频率（点击直输）+ 四参数 2×2（src=fm 才显示） */
    '<div class="fmfreqrow" id="fmFreqRow" style="display:none">' +
    '<button class="freqBig" id="hfreqBig" title="点击直接输入频率"></button>' +
    '<span class="fmgrid" id="fmChips">' +
    '<button class="minichip" id="fsStep" title="步进">步进 <b>—</b></button>' +
    '<button class="minichip" id="fsBw" title="频宽">频宽 <b>—</b></button>' +
    '<button class="minichip" id="fsDen" title="降噪">降噪 <b>—</b></button>' +
    '<button class="minichip" id="fsSq" title="静噪">静噪 <b>—</b></button>' +
    '</span>' +
    '</div>' +
    /* 播放进度（播客/WebDAV 文件；dur=0 直播则隐藏）——拖动即定位 */
    '<div id="seekRow" style="display:none">' +
    '<div class="seekTrack" id="seekTrack">' +
    '<div class="seekBuf" id="seekBuf"></div>' +
    '<div class="seekFill" id="seekFill"></div>' +
    '<div class="seekThumb" id="seekThumb"></div>' +
    '</div>' +
    '<div class="seekTimes"><span id="posTxt">0:00</span><span id="durTxt">0:00</span></div>' +
    '</div>' +
    /* 收音机控制行：模式=分段 Tab 签（一个外框内三段，2026-11-18 用户定案）+ 右侧导航 */
    '<div id="fmCtl" style="display:none">' +
    '<div class="frow" style="gap:6px">' +
    '<span class="segctl">' +
    '<button class="mchip" data-m="seek" title="自动搜索：找下一个信号台"><span class="mi">📡</span>搜索</button>' +
    '<button class="mchip" data-m="manual" title="手动：按步进微调频率"><span class="mi">🎛</span>手动</button>' +
    '<button class="mchip on" data-m="list" title="电台列表：跳转预置台"><span class="mi">📃</span>电台</button>' +
    '</span>' +
    '<button id="fsPrev">◀上一台</button>' +
    '<button id="fsNext">下一台▶</button>' +
    '</div>' +
    '</div>' +
    /* 音量紧凑一行（V1：图标+细条+数字）+ 睡眠定时收成小胶囊（点开下拉） */
    '<div class="volrow2" id="volRow">' +
    '<span class="volic">🔊</span>' +
    '<input type="range" id="vol" min="0" max="31">' +
    '<span class="volval" id="volTxt">—</span>' +
    '<button class="sleepchip" id="sleepChip" title="睡眠定时">⏱ 睡眠</button>' +
    '<div class="sleepMenu" id="sleepMenu" style="display:none">' +
    '<button data-sleep="30">30分钟</button>' +
    '<button data-sleep="60">60分钟</button>' +
    '<button data-sleep="120">120分钟</button>' +
    '<button data-sleep="0">关闭</button>' +
    '</div>' +
    '</div>' +
    '</div>' +
    '</div>' +
    /* Tab 行下移至双列区上方（用户批图 2026-11-14 + IA 重排：收藏 Tab/网收改名/配置移独立页） */
    '<div class="htabsrow"><span class="htabs">' +
    '<button id="tbFav" class="on">⭐ 收藏</button>' +
    '<button id="tbNet">🌐 网络电台</button>' +
    '<button id="tbFm">📻 收音机</button>' +
    '<button id="tbPod">📁 网盘</button>' +
    '</span></div>' +
    '<div class="duo" id="duoGrid">' +
    '<div class="listcard" id="leftCard"><div id="leftScroll"></div></div>' +
    '<div class="listcard" id="rightCard"><div class="rhead" id="rHead">—</div>' +
    '<div class="rows" id="rightRows"></div>' +
    '<div class="more"><button id="moreBtn">加载更多</button></div>' +
    '</div></div>' +
    '</div></div>' +
    /* ================= 屏3：设备配置（独立页；IA 重排 2026-11-14，方案 docs/远程控制主页IA重排方案.md） ================= */
    '<div id="scrCfg" class="rc-wrap" style="display:none">' +
    '<div class="cfgbar">' +
    '<span class="devpill" id="cfgBack" title="返回主页">&lt; 返回</span>' +
    '<span class="grow"></span>' +
    '<span class="cfgtitleinfo" id="cfgTitleInfo"></span>' + /* 设备信息=次要信息（用户定案 2026-11-15：标题前小字体） */
    '<span class="brand" style="font-size:15px">设备配置</span>' +
    '</div>' +
    /* 迷你播放条（方案 D3：独立页保持播放可见性；数据随 1s status 渲染） */
    '<div class="minibar">' +
    '<div class="mbmain"><div class="mname" id="mbName">—</div><div class="msub" id="mbSub"></div></div>' +
    '<button class="ppbtn" id="mbPP" style="min-width:42px;height:42px;font-size:17px">⏸</button>' +
    '</div>' +
    /* 配置面板（IA 重构 v2.1：左列=设置目录（cfgNav），右列=子项内容（cfgSub 动态渲染）） */
    '<div class="duo" id="cfgDuo">' +
    '<div class="listcard" id="cfgNavCol"><div id="cfgNav"></div></div>' +
    '<div class="listcard" id="cfgPane"><div id="cfgSub"><div class="sec">选择左侧设置项</div></div></div>' +
    '</div>' +
    '</div>' +
    /* 全局 toast 宿主（IA 重构曾漏挂：toast() 取 null 抛异常 → 保存/失败提示全链中断，
     * 真机五项验收实锤；样式 .toast 既有） */
    '<div class="toast" id="toast"></div>' +
    /* 频率直输浮窗（FM 源 hero 频率段点击呼出；键盘事件委托见 feBind） */
    '<div class="fe-wrap" id="feWrap" style="display:none">' +
    '<div class="fe-box" id="feBox">' +
    '<div class="fe-head"><span class="fe-title">输入频率</span>' +
    '<button class="fe-x" id="feX" title="取消">✕</button></div>' +
    '<div class="fe-slot-row" id="feSlots"></div>' +
    '<div class="fe-pad" id="fePad">' +
    '<button class="fe-k" data-d="7">7</button><button class="fe-k" data-d="8">8</button><button class="fe-k" data-d="9">9</button><button class="fe-f" data-u="khz">kHz</button>' +
    '<button class="fe-k" data-d="4">4</button><button class="fe-k" data-d="5">5</button><button class="fe-k" data-d="6">6</button><button class="fe-f" data-u="mhz">MHz</button>' +
    '<button class="fe-k" data-d="1">1</button><button class="fe-k" data-d="2">2</button><button class="fe-k" data-d="3">3</button><button class="fe-f" data-clear="1">清空</button>' +
    '<button class="fe-k" data-dot="1">.</button><button class="fe-k" data-d="0">0</button><button class="fe-k fe-bs" data-bs="1">⌫</button><button class="fe-f fe-ok" data-ok="1">调谐</button>' +
    '</div>' +
    '</div>' +
    '</div>' +
    /* 频率改名弹窗（RC 页输入，设备屏只显示；独立 freqalias 表，不碰预置槽） */
    '<div class="fe-wrap" id="rnWrap" style="display:none">' +
    '<div class="fe-box rn-box">' +
    '<div class="fe-head"><span class="fe-title" id="rnTitle">给频率命名</span>' +
    '<button class="fe-x" id="rnX" title="取消">✕</button></div>' +
    '<input class="rn-input" id="rnInput" type="text" autocomplete="off" enterkeyhint="done" placeholder="输入台名">' +
    '<div class="rn-meta"><span id="rnCount">0/48 字节</span>' +
    '<span id="rnHint"></span></div>' +
    '<div class="rn-note">不支持引号/反斜杠/换行；生僻字可能不在设备字库，显示为空白/方块。</div>' +
    '<div class="rn-actions"><button class="rn-clear" id="rnClear">恢复默认</button>' +
    '<span class="rn-sp"></span><button id="rnCancel">取消</button>' +
    '<button class="pri" id="rnSave">保存</button></div>' +
    '</div>' +
    '</div>' +
    /* 网站解析弹窗（2026-12-01 用户定案）：左=源清单（类别名+URL+逐源状态），
     * 右=选中源节目列表；进度条/下发/结论全在弹窗闭环 */
    '<div class="fe-wrap" id="ppWrap" style="display:none">' +
    '<div class="fe-box pp-box">' +
    '<div class="fe-head"><span class="fe-title">网站解析并下发</span>' +
    '<button class="fe-x" id="ppX" title="关闭">✕</button></div>' +
    '<div class="pp-bar" id="ppBar"><i id="ppBarI"></i></div>' +
    '<div class="pp-cols">' +
    '<div class="pp-left" id="ppLeft"></div>' +
    '<div class="pp-right" id="ppRight"><div class="pp-empty">解析中…左侧点源看节目</div></div>' +
    '</div>' +
    '<div class="pp-foot">' +
    '<span class="pp-msg" id="ppMsg">准备…</span>' +
    '<button id="ppClose">关闭</button>' +
    '<button class="pri" id="ppPush" style="display:none">下发到设备</button>' +
    '</div>' +
    '</div>' +
    '</div>';

  function $(id) { return document.getElementById(id); }
  $("manIp").value = (/^\d{1,3}(\.\d{1,3}){3}$/.test(h) && !hostIsDev) ? h : g_ip;

  function toast(msg) {
    var t = $("toast");
    t.textContent = msg;
    t.style.display = "block";
    clearTimeout(toast.t);
    toast.t = setTimeout(function () { t.style.display = "none"; }, 2500);
  }
  /* HTML 文本转义（NAS 文件名可含 <>&"；清单类拼接统一走它） */
  function escH(s) {
    return String(s == null ? "" : s).replace(/&/g, "&amp;").replace(/</g, "&lt;")
      .replace(/>/g, "&gt;").replace(/"/g, "&quot;");
  }

  /* ================= 局域网扫描（发现页核心；用户定案「打开 APP→设备扫描」） =================
   * 2026-11-17 用户报障三连修：
   * 1) 状态三态化（chk 检测中 / online 在线 / 离线）：扫描或进发现页时所有记忆设备先置
   *    检测中，探测结果逐台回填——不再出现「先全可用、扫完突然全不可用」的横跳；
   * 2) 探测改 ?xrc=1 简单 GET（设备网关对 X-RC 头与查询串等价放行）：跨源不再逐 IP
   *    发 CORS 预检 OPTIONS，单往返、单客户端串行服务器压力减半；
   * 3) 真并发池（2026-11-17 用户问「可以多线程扫描吗」）：浏览器 JS 无真线程，这类扫描
   *    是 I/O 并发——本实现 128 路并发 fetch（回调续跑，旧实现 while 里同步抽干队列 =
   *    254 个请求同时发出，手机端连接风暴下超时会把在线设备误判离线）；
   * 4) 记忆设备优先探测：先把 remembered IP 提到队头，进扫描数十毫秒内就落定在线态，
   *    其余 IP 继续扫（发现新设备）。 */
  function probeDev(ip, timeoutMs, cb) {
    var ctl = new AbortController();
    var to = setTimeout(function () { ctl.abort(); }, timeoutMs || 1200);
    fetch("http://" + ip + ":8123/api/rc/status?xrc=1", { signal: ctl.signal })
      .then(function (r) { clearTimeout(to); return r.json(); })
      .then(function (j) { cb(j && j.ok ? { ip: ip, name: j.name || "MyRadio", fw: j.fw || "" } : null); })
      .catch(function () { clearTimeout(to); cb(null); });
  }
  /* 发现页在线态刷新：无记忆设备→扫一轮；有→全部置「检测中」逐台真探测。
   * 进发现页（含启动、从主页返回）都走这里——旧实现只在启动时探一次，且失败保持
   * 缓存值，回页看到的是过期在线标记（2026-11-17 用户报障同源问题一并收口）。 */
  function verifyDevStates() {
    if (g_scanning) return;
    if (!g_devs.length) { startScan(); return; }
    Array.prototype.forEach.call(g_devs, function (d) {
      d.chk = true; d.online = false; d.vgen = (d.vgen || 0) + 1;
    });
    renderCircles();
    Array.prototype.forEach.call(g_devs, function (d) {
      var gen = d.vgen;
      probeDev(d.ip, 1500, function (r) {
        if (d.vgen !== gen) return; /* 期间有新一轮（扫描/重探）接手，丢弃旧结论 */
        d.chk = false;
        d.online = !!r;
        if (r) { d.name = r.name; d.fw = r.fw; }
        localStorage.rc_devices = JSON.stringify(g_devs);
        if (g_scr === "dev") renderCircles();
      });
    });
  }
  function startScan() {
    if (g_scanning) return;
    g_scanning = true;
    $("btnScan").className = "scanbtn scanning";
    $("scanTxt").textContent = "正在扫描…";
    var base = scanBase();
    var ips = [];
    for (var i = 1; i <= 254; i++) ips.push(base + "." + i);
    /* 记忆设备优先：提到队头（不在本网段的也照探，但只探一次） */
    var pri = [], seen = {};
    Array.prototype.forEach.call(g_devs, function (d) {
      if (d.ip && !seen[d.ip]) { seen[d.ip] = 1; pri.push(d.ip); }
    });
    ips = pri.concat(ips.filter(function (ip) { return !seen[ip]; }));
    var total = ips.length, next = 0, done = 0, nfound = 0;
    /* 扫描起点：记忆设备一律回到「检测中」（缓存态不冒充在线） */
    Array.prototype.forEach.call(g_devs, function (d) {
      d.chk = true; d.online = false; d.vgen = (d.vgen || 0) + 1;
    });
    renderCircles();
    function applyFound(d) {
      nfound++;
      var hit = null;
      for (var i2 = 0; i2 < g_devs.length; i2++) if (g_devs[i2].ip === d.ip) { hit = g_devs[i2]; break; }
      if (!hit) {
        hit = { ip: d.ip, name: d.name, fw: d.fw, online: true, chk: false };
        g_devs.unshift(hit);
      }
      hit.vgen = (hit.vgen || 0) + 1;
      hit.online = true; hit.chk = false; hit.name = d.name; hit.fw = d.fw;
      if (g_devs.length > 12) g_devs.length = 12;
      localStorage.rc_devices = JSON.stringify(g_devs);
      renderCircles(); /* 逐台回填：扫到一台亮一台，不再等整轮结束 */
    }
    function sweepDone() {
      g_scanning = false;
      $("btnScan").className = "scanbtn";
      $("scanTxt").textContent = "重新扫描";
      /* 整轮结束仍未命中的（含探测失败）⇒ 离线 */
      Array.prototype.forEach.call(g_devs, function (d) {
        if (d.chk) { d.chk = false; d.online = false; d.vgen = (d.vgen || 0) + 1; }
      });
      if (g_devs.length > 12) g_devs.length = 12;
      localStorage.rc_devices = JSON.stringify(g_devs);
      renderCircles();
      toast(nfound ? "发现 " + nfound + " 台设备，点选进入" : "未发现设备（确认已开启远程控制）");
    }
    function worker() {
      if (next >= total) return;
      var ip = ips[next++];
      probeDev(ip, 900, function (d) {
        if (d) applyFound(d);
        done++;
        if (done % 32 === 0) $("scanTxt").textContent = "正在扫描… " + done + "/" + total;
        if (done >= total) sweepDone();
        else worker(); /* 回调续跑：真并发上限=派工路数 */
      });
    }
    /* 128 路并发：254 个 IP 两波扫完（实测整轮 ~2s；浏览器无真线程，这里靠 I/O 并发）。
     * 记忆设备排在队头=第一波就出结果；再往上加收益递减且挤占手机连接池 */
    for (var w = 0; w < 128; w++) worker();
  }
  $("btnScan").onclick = startScan;

  /* ================= API 层（契约 §4.1：恒带 X-RC；6s 超时） =================
   * opt.silent=true：后台轮询请求，失败不弹提示、不改连通态（连通性由 1s 状态
   * 轮询的滞回判定统一裁决——否则任意一次超时都会与下一次成功形成
   * 「设备忙或离线 / 已连接」横跳，2026-11-15 用户实锤）。 */
  /* ================= API 层（xrc=1 走查询串：跨源"简单请求"免 CORS 预检，
   * 每个列表 URL 一次 OPTIONS 在播放态 ~200ms、列表装载直接翻倍——2026-11-15 实测。
   * POST 用 text/plain 载体（设备不看 Content-Type），同为简单请求；6s 超时） ===== */
  function api(path, body, opt) {
    opt = opt || {};
    /* 错误人话化（2026-11-17 提速批）：HTTP 码 → 固定话术；422 保留设备业务细节 */
    var API_MSG = {
      400: "参数无效", 403: "无权限", 404: "不存在或已删除", 405: "不支持的操作",
      409: "设备端数据已变化，请重试", 413: "内容过大", 429: "操作过快，请稍等",
      431: "请求头过大", 503: "设备忙，稍后重试"
    };
    var attempt = 0;
    function once() {
      attempt++;
      var sep = path.indexOf("?") >= 0 ? "&" : "?";
      var url = "http://" + g_ip + ":8123/api/rc/" + path + sep + "xrc=1";
      var req = { headers: {} };
      if (body !== undefined) {
        req.method = "POST";
        req.body = body;
        req.headers["Content-Type"] = "text/plain";
      }
      var ctl = new AbortController();
      var timer = setTimeout(function () { ctl.abort(); }, opt.timeoutMs || 6000);
      req.signal = ctl.signal;
      return fetch(url, req)
        .then(function (r) { clearTimeout(timer); return r.json().then(function (j) { return { code: r.status, j: j }; }); })
        .then(function (p) {
          if (!p.j.ok) {
            if (!opt.silent) {
              var msg = API_MSG[p.code] || "失败(" + p.code + ")";
              if (p.code === 422 && (p.j.msg || p.j.err)) msg = p.j.msg || p.j.err;
              toast(msg);
            }
            return null;
          }
          return p.j;
        })
        .catch(function () {
          clearTimeout(timer);
          /* GET 幂等重试一次（2026-11-17 提速批：偶发尖峰不再直接失败） */
          if (body === undefined && attempt < 2) {
            return new Promise(function (res) { setTimeout(res, 250); }).then(once);
          }
          if (!opt.silent) {
            /* 前台操作失败限频提示（8s 一次）；连通态不在此判定 */
            var now = Date.now();
            if (now - g_netToastMs > 8000) {
              g_netToastMs = now;
              toast("请求失败：设备忙或离线");
            }
          }
          return null;
        });
    }
    return once();
  }
  /* 连通态滞回：连续 3 次状态轮询失败才判离线；连续 2 次成功才报已连接。
   * 单次尖峰（真机实测 status 偶发 3.17s）不再引发横跳。 */
  var g_pollBusy = false, g_offN = 0, g_okN = 0, g_netToastMs = 0, g_lastPollMs = 0;
  /* 列表批量装载期暂停状态轮询（>0 时 pollOnce 只挂 400ms 不发请求）：
   * 单客户端通道让给列表小包，装载完 pollNow 补一拍。 */
  var g_listLoading = 0;
  function pollOnline(ok) {
    if (ok) {
      g_offN = 0;
      if (g_online === false) {
        if (++g_okN >= 2) { g_online = true; toast("已连接"); }
      } else {
        g_online = true;
        g_okN = 0;
      }
    } else {
      g_okN = 0;
      if (g_online !== false) {
        if (++g_offN >= 3) { g_online = false; toast("设备忙或离线：稍后重试"); }
      } else {
        g_offN++;
      }
    }
  }

  /* ================= 三屏路由（IA 重排 2026-11-14：dev | home | cfg 独立配置屏） ================= */
  function showScreen(scr) {
    g_scr = scr;
    $("scrDev").style.display = scr === "dev" ? "" : "none";
    $("scrHome").style.display = scr === "home" ? "" : "none";
    $("scrCfg").style.display = scr === "cfg" ? "" : "none";
    if (scr === "dev") verifyDevStates(); /* 进发现页即真实探测（不留缓存在线态） */
    if (scr === "home" && g_tab === "fm" && g_presetsDirty) loadPresets(true);
    if (scr === "cfg") {
      $("cfgPane").style.display = "";
      cfgRenderNav(); /* IA 重构 v2.1：配置屏左列=设置目录（cfgNav），右列=cfgRenderSub */
      cfgRenderSub();
    }
    pollGate();
    window.scrollTo(0, 0);
  }
  function enterDevice(ip, name) {
    g_ip = ip;
    g_devName = name || "MyRadio";
    localStorage.rc_ip = ip;
    if (name) localStorage.rc_devname = name;
    rememberDev(ip, name, "");
    $("devNameTop").textContent = g_devName;
    showScreen("home");
    renderLeft();  /* 首屏渲染（loadAll 异步回填真数据） */
    renderRight();
    renderCachedStatus(); /* 上次状态秒开（真状态随后覆盖） */
    pollOnce();
    loadAll();
    startEvents(); /* SSE 事件流（2026-11-17 提速批）：变化即推，轮询降 5s 兜底 */
  }
  $("devPill").onclick = function () { stopEvents(); showScreen("dev"); };

  /* ================= Tab 切换（IA 重排 2026-11-14：收藏/网络收音机/收音机/WebDav；
   * 设置移顶栏 ⚙ 独立配置页） ================= */
  function setTab(t) {
    g_tab = t;
    $("tbFav").className = t === "fav" ? "on" : "";
    $("tbNet").className = t === "net" ? "on" : "";
    $("tbFm").className = t === "fm" ? "on" : "";
    $("tbPod").className = t === "pod" ? "on" : "";
    renderLeft();
    renderRight();
    if (t === "pod") pollOnce(); /* WebDav Tab 即时首拉（不等 1s 轮询拍） */
    if (t === "fav") loadFavs();
    if (t === "net") { if (!g_srcs) loadSrcs(); loadStations(); }
    if (t === "fm") { if (!g_bands) loadBands(); if (!g_presets || g_presetsDirty) loadPresets(true); }
  }
  $("tbFav").onclick = function () { setTab("fav"); };
  $("tbNet").onclick = function () { setTab("net"); };
  $("tbFm").onclick = function () { setTab("fm"); };
  $("tbPod").onclick = function () { setTab("pod"); };
  $("btnCfg").onclick = function () { showScreen("cfg"); };
  $("cfgBack").onclick = function () { showScreen("home"); };

  /* ================= 配置页（IA 重构 v2.1：三组导航+子项内容+dirty） ================= */
  function cfgBindSub() {
    /* 子项内容渲染后的元素绑定（cfgSub 每次重建，绑定随渲染走）；
     * textarea 追加自适应高度（编辑时框随内容伸缩） */
    Array.prototype.forEach.call(document.querySelectorAll("#cfgSub input, #cfgSub textarea"), function (e) {
      e.addEventListener("input", cfgDirtyRefresh);
      if (e.tagName === "TEXTAREA")
        e.addEventListener("input", function () { fitTextareaEl(e, 160); });
    });
    var sv = document.getElementById("cfgSaveBtn");
    if (sv) sv.onclick = cfgSaveSub;
    /* 「从订阅地址拉取」=数据获取辅助（不是保存）；只在本地文本框内出现 */
    var snap = document.getElementById("txtSnap");
    if (snap) snap.onclick = function () { cfgPullFromUrl(kindOfSub()); };
    /* 网站解析下发（三概念模型：③解析动作读②本地文本；txtArea 恒显） */
    var ppb = document.getElementById("podParseBtn");
    if (ppb) ppb.onclick = function () {
      var ta = document.getElementById("txtArea");
      podParseStart(ta ? ta.value : "");
    };
    var ppp = document.getElementById("ppPush");
    if (ppp) ppp.onclick = podPrepPush;
    var ppx = document.getElementById("ppX");
    if (ppx) ppx.onclick = podModalClose;
    var ppc = document.getElementById("ppClose");
    if (ppc) ppc.onclick = podModalClose;
    var wsv = document.getElementById("wdSaveBtn") || document.getElementById("wdSave");
    if (wsv) wsv.onclick = cfgSaveWebdav;
    var wcv = document.getElementById("wdCredSave");
    if (wcv) wcv.onclick = cfgSaveWebdavCred;
    var wtest = document.getElementById("wdTest");
    if (wtest) wtest.onclick = function () {
      /* 测试连接：触发设备 PROPFIND 探测（wd/ls），按 fail/total 报结果 */
      var msg = document.getElementById("wdCredMsg");
      if (msg) msg.textContent = "测试中…";
      api("wd/nav", JSON.stringify({ act: "root" })).then(function (j) {
        if (!j) { if (msg) msg.textContent = "测试失败：设备忙"; return; }
        var t0 = Date.now();
        (function poll() {
          api("wd/ls?off=0").then(function (ls) {
            if (!ls) { if (msg) msg.textContent = "测试失败：无响应"; return; }
            if (ls.busy && Date.now() - t0 < 30000) { setTimeout(poll, 1500); return; }
            if (ls.fail) { if (msg) msg.textContent = "失败：" + wdFailTxt(ls.fail); return; }
            if (msg) msg.textContent = "连接正常（" + (ls.total || 0) + " 项）";
          });
        })();
      });
    };
    var wclr = document.getElementById("wdClr");
    if (wclr) wclr.onclick = function () {
      if (!confirm("清除 WebDAV 用户名与密码？（服务器地址保留）")) return;
      api("webdav", JSON.stringify({ clrPwd: true })).then(function (j) {
        if (j) {
          toast("凭据已清除");
          g_wdPwdSet = false;
          cfgRenderSub();
        }
      });
    };
    var pf = document.getElementById("podRefresh");
    if (pf) pf.onclick = function () {
      api("podrefresh", "{}").then(function (j) { if (j) toast("播客订阅刷新已触发"); });
    };
    var fms = document.getElementById("fmNamesSave");
    if (fms) fms.onclick = fmNamesSave;
    var fac = document.getElementById("fmAliasClear");
    if (fac) {
      g_aliasClearArmed = false;
      fac.style.display = g_aliasCap ? "" : "none";
      fac.onclick = fmAliasClearClick;
    }
    var fmr = document.getElementById("fmNamesReset");
    if (fmr) fmr.onclick = fmNamesReset;
    var fmrt = document.getElementById("fmNamesRetry");
    if (fmrt) fmrt.onclick = function () { loadFmNames(); };
    var pss = document.getElementById("pstSave");
    if (pss) pss.onclick = pstSave;
    var psr = document.getElementById("pstRetry");
    if (psr) psr.onclick = function () { loadPstEditor(); };
    var rbr = document.getElementById("rbReboot");
    if (rbr) rbr.onclick = rbRebootClick;
    Array.prototype.forEach.call(["rbExport", "rbImport"], function (id) {
      var b = document.getElementById(id);
      if (b) b.onclick = function () { toast("功能即将上线"); };
    });
    var wfa = document.getElementById("wfAdd");
    if (wfa) wfa.onclick = wfAddClick;
    /* 天气城市：按名搜索（300ms 防抖；纯 ASCII 不搜，与门户同口径） */
    var wq = document.getElementById("wxQ");
    if (wq) {
      wq.addEventListener("input", function () {
        var v = this.value;
        clearTimeout(g_city.timer);
        g_city.timer = setTimeout(function () { wxCitySearch(v); }, 300);
      });
    }
    var wclr2 = document.getElementById("wxClear");
    if (wclr2) wclr2.onclick = function () {
      if (!confirm("恢复默认城市？（清除当前城市码）")) return;
      api("cfg", JSON.stringify({ city: "" })).then(function (j) {
        if (j) {
          toast("已恢复默认城市");
          g_city.selLabel = "";
          cfgRenderSub();
        } else {
          cfgMsgSet("恢复默认城市失败", true);
        }
      });
    };
  }
  /* ===== 内容源：模式单选=纯 UI 切换（不写设备；保存才落设备） =====
   * 旧实现 change 即 POST txt/mode → 无本地副本 422 → 重渲回弹（用户报障
   * 「切本地文本页面没变化」根因）。选择与落设备解耦后，编辑框立即可见。 */
  function cfgSaveSub() {
    /* 唯一保存按钮：内容源=①+②差异双写（cfgSaveContentSrc）；其余子项=表单保存。
     * 无改动时不再用 disabled（点击被浏览器吞掉=零反馈），改为灰态+显式回执。 */
    var btn = document.getElementById("cfgSaveBtn");
    if (btn && btn.classList.contains("dis")) {
      cfgMsgSet("没有需要保存的修改", false);
      toast("没有需要保存的修改");
      return;
    }
    cfgMsgSet("保存中…", false);
    if (g_cfg.sub === "ota" || g_cfg.sub === "city") {
      var body = {};
      body[g_cfg.sub === "ota" ? "otaUrl" : "city"] = document.getElementById(g_cfg.sub === "ota" ? "cfgOta" : "cfgCity").value.trim();
      api("cfg", JSON.stringify(body)).then(function (j) {
        if (j) {
          toast("已保存");
          cfgMsgSet("已保存", false);
          cfgDirtyMark(); cfgDirtyRefresh(); cfgRenderSub();
        } else {
          cfgMsgSet("保存失败（设备拒绝或忙）", true);
        }
      });
    } else if (g_cfg.sub === "webdav") {
      cfgSaveWebdav();
    } else if (g_cfg.sub === "netradio" || g_cfg.sub === "podcast") {
      cfgSaveContentSrc(kindOfSub());
    }
  }
  /* 三概念唯一保存（2026-12-01 用户定案）：①订阅地址与②本地文本差异双写——
   * URL 变了→POST cfg；文本变了→kind=0/1 分块上传（commit 自动切设备本地模式，
   * 模式概念对页面隐藏）。全部无差异=灰态由 dirty 机制给出显式回执。 */
  function cfgSaveContentSrc(kind) {
    var isNet = kind === "net";
    var inp = document.getElementById("txtUrl");
    var ta = document.getElementById("txtArea");
    var urlNow = inp ? inp.value.trim() : "";
    var txtNow = ta ? ta.value : "";
    var urlBase = (window.__rcSrcBase && window.__rcSrcBase.url) || "";
    var urlChanged = urlNow !== urlBase;
    if (!g_txt.loaded) {
      /* 文本基线未知（在途/读取失败）：仅当 URL 有变且文本框为空时允许只存 URL，
       * 其余拒绝（设备真值未知时整文上传=误清空风险，VHF 教训口径）。 */
      if (urlChanged && txtNow === "") {
        var bodyOnly = isNet ? { radiourl: urlNow } : { podUrl: urlNow };
        api("cfg", JSON.stringify(bodyOnly)).then(function (j) {
          if (j) {
            window.__rcSrcBase.url = urlNow;
            toast("订阅地址已保存");
            cfgMsgSet("订阅地址已保存", false);
            cfgDirtyMark(); cfgDirtyRefresh();
          } else cfgMsgSet("订阅地址保存失败（设备拒绝或忙）", true);
        });
        return;
      }
      if (g_txt.loading) {
        toast("本地文本载入中，请稍候再保存");
        cfgMsgSet("本地文本载入中，请稍候再保存", false);
      } else {
        toast("本地文本尚未载入（读取失败），请点「重试」");
        cfgMsgSet("本地文本尚未载入（读取失败），请点「重试」", true);
      }
      return;
    }
    var txtChanged = txtNow !== (g_txt.text || "");
    if (txtChanged && txtNow === "") {
      /* 防误清空（VHF 教训口径）：清空不落设备 */
      toast("本地文本为空，未保存");
      cfgMsgSet("本地文本为空，未保存（防误清空）", true);
      return;
    }
    if (!isNet && txtChanged && window.__rcPodMode === 2) {
      /* 设备在解析清单模式时保存②=切回 RSS 重新导入（原「退出」的等效语义，
       * 下发后视图撤销后把防误覆盖确认移到保存动作上） */
      if (!confirm("保存将使设备切回 RSS 模式并重新导入（现有解析清单将被覆盖）。确认保存？")) {
        cfgMsgSet("已取消保存", false);
        return;
      }
    }
    var steps = [];
    if (urlChanged) steps.push(function (next) {
      var body = isNet ? { radiourl: urlNow } : { podUrl: urlNow };
      api("cfg", JSON.stringify(body)).then(function (j) {
        if (!j) { cfgMsgSet("订阅地址保存失败（设备拒绝或忙）", true); return; }
        window.__rcSrcBase.url = urlNow;
        next();
      });
    });
    if (txtChanged) steps.push(function (next) {
      var bytes = new TextEncoder().encode(txtNow).length;
      var nChunks = Math.max(1, Math.ceil(bytes / 300));
      cfgMsgSet("上传中 0/" + nChunks + " 块…", false);
      cfgTxtSave(isNet ? 0 : 1, txtNow, function (done, total) {
        cfgMsgSet("上传中 " + done + "/" + total + " 块…", false);
      }, 30000).then(function () {
        g_txt.text = txtNow;
        next();
      }, function (e) {
        cfgMsgSet("本地文本保存失败：" + e, true);
      });
    });
    if (!steps.length) {
      cfgMsgSet("没有需要保存的修改", false);
      return;
    }
    cfgMsgSet("保存中…", false);
    (function run(i) {
      if (i >= steps.length) {
        toast("已保存");
        cfgMsgSet("已保存", false);
        cfgRenderSub(); /* 重渲=基线刷新为已保存值 */
        return;
      }
      steps[i](function () { run(i + 1); });
    })(0);
  }
  /* 同步到本地文本：URL 有改动先落地址（差异锚 __rcSrcBase），再设备端拉取落盘；
   * 完成后重渲拉全文。文案去模式化（2026-12-01 用户定案）。 */
  function cfgPullFromUrl(kind) {
    var inp = document.getElementById("txtUrl");
    var urlNow = inp ? inp.value.trim() : "";
    var urlBase = (window.__rcSrcBase && window.__rcSrcBase.url) || "";
    var go = function () {
      api("txt/snap", JSON.stringify({ kind: kind === "net" ? 0 : 1 })).then(function (j) {
        if (!j) { cfgMsgSet("拉取请求失败（设备拒绝或忙）", true); return; }
        toast("已开始从订阅地址同步…");
        cfgMsgSet("正在从订阅地址同步…", false);
        var tries = 0;
        (function pollMode() {
          api("cfg").then(function (c) {
            if (!c) return;
            var m = kind === "net" ? c.radioMode : c.podMode;
            if (m === 1) {
              g_txt.loaded = false;
              toast("同步完成");
              cfgMsgSet("同步完成", false);
              cfgRenderSub();
              return;
            }
            if (++tries >= 10) {
              toast("同步超时，请稍后重试");
              cfgMsgSet("同步超时，请稍后重试", true);
              return;
            }
            setTimeout(pollMode, 1500);
          });
        })();
      });
    };
    if (urlNow !== urlBase) {
      var body = kind === "net" ? { radiourl: urlNow } : { podUrl: urlNow };
      api("cfg", JSON.stringify(body)).then(function (j) {
        if (!j) { cfgMsgSet("订阅地址保存失败，无法同步", true); return; }
        window.__rcSrcBase.url = urlNow;
        go();
      });
      return;
    }
    go();
  }
  function cfgSaveWebdav() {
    /* 连接节（地址+目录）保存——凭据走 wdCredSave 独立节（用户定案 2026-11-15） */
    var body = {
      url: $("wdUrl").value.trim(),
      dir: $("wdDir").value.trim()
    };
    if (!body.url && g_wdHas) body.confirm = confirm("清空服务器地址将清除全部 WebDAV 配置，确认？");
    api("webdav", JSON.stringify(body)).then(function (j) {
      if (j) {
        toast("WebDAV 地址已保存");
        setWdMsg("WebDAV 地址已保存", false);
        cfgDirtyMark(); cfgDirtyRefresh();
      } else {
        setWdMsg("WebDAV 地址保存失败", true);
      }
    });
  }
  /* WebDAV 动作行回执（保存/凭据/测试共用 wdCredMsg） */
  function setWdMsg(text, err) {
    var el = document.getElementById("wdCredMsg");
    if (!el) return;
    el.textContent = text || "";
    el.style.color = err ? "#e07a6a" : "#7ec97e";
  }
  function cfgSaveWebdavCred() {
    /* 凭据节独立保存：user+pwd（pwd 留空=不改；清除凭据另有 wdClr） */
    var body = {
      user: $("wdUser").value.trim()
    };
    if ($("wdPwd").value.length) body.pwd = $("wdPwd").value;
    api("webdav", JSON.stringify(body)).then(function (j) {
      if (j) {
        toast("凭据已设置");
        setWdMsg("凭据已设置", false);
        $("wdPwd").value = "";
        $("wdPwd").placeholder = "已设置——输入新密码可修改";
        g_wdPwdSet = true;
      } else {
        setWdMsg("凭据保存失败", true);
      }
    });
  }
  /* ---- 大文本分块（方案 §5）：export 拼全量 / begin-chunk-commit 上传 ---- */
  function cfgTxtOpen(kind) {
    /* export 分块拉全量（≤1.5KB/块串接）——返回 Promise<string>。
     * TextDecoder 必须 stream:true：块边界可能劈开 UTF-8 多字节字符，逐块独立
     * decode 会把半个字符变 U+FFFD（2026-11-15 五项修复复核发现的潜伏损坏面）。 */
    return new Promise(function (resolve) {
      var chunks = [], off = 0;
      var dec = new TextDecoder();
      (function next() {
        api("txt/export?kind=" + kind + "&off=" + off).then(function (j) {
          if (!j) { resolve(null); return; }
          var bin = atob(j.b64 || "");
          var bytes = new Uint8Array(bin.length);
          for (var i = 0; i < bin.length; i++) bytes[i] = bin.charCodeAt(i);
          chunks.push(dec.decode(bytes, { stream: true }));
          off += bin.length;
          if (!j.eof && bin.length) { setTimeout(next, 60); return; }
          chunks.push(dec.decode()); /* flush 尾部残字节 */
          resolve(chunks.join(""));
        });
      })();
    });
  }
  function cfgTxtSave(kind, text, onProg, timeoutMs, chunkBytes) {
    /* begin→chunk（字节切+UTF-8 边界回退+base64）→commit；返回 Promise。
     * kind：0=电台源 1=播客源 2=FM 台名纯文本 3=节目清单纯文本 4=预解析清单
     * （2.26.49 B 方案）；onProg 缺省=内容源进度钩子；timeoutMs 缺省 6s
     * （commit 全量替换慢，kind=3 调用方给 30s）；chunkBytes 缺省 300（历史口径），
     * kind=4 用 1050（b64 后 1400 ≤ 设备 RC_TXT_CHUNK_MAX=1440——512KB 短块要
     * 24 分钟，1050B 档 ≈24s）。 */
    var prog = onProg || cfgUploadProgressHook;
    var CHUNK = chunkBytes || 300;
    var to = { timeoutMs: timeoutMs };
    return new Promise(function (resolve, reject) {
      api("txt/begin", JSON.stringify({ kind: kind })).then(function (j) {
        if (!j) { reject("begin 失败"); return; }
        var sid = j.sid;
        var bytes = new TextEncoder().encode(text);
        var i = 0, seq = 0;
        var totalChunks = Math.max(1, Math.ceil(bytes.length / CHUNK));
        (function next() {
          if (i >= bytes.length) {
            api("txt/commit", JSON.stringify({ sid: sid, mtime: j.size || 0 }), to).then(function (c) {
              resolve(c);
            }, function (e) { reject(e); });
            return;
          }
          var end = i + CHUNK;
          /* UTF-8 边界回退：块尾字节是多字节序列中间则回退 */
          while (end < bytes.length && (bytes[end] & 0xC0) === 0x80) end--;
          var slice = bytes.subarray(i, end);
          var b64 = btoa(String.fromCharCode.apply(null, slice));
          api("txt/chunk", JSON.stringify({ sid: sid, seq: seq, data: b64 })).then(function (c) {
            if (!c) { reject("chunk 被拒"); return; }
            i = end; seq++;
            prog(seq, totalChunks); /* 真进度：设备慢时不再像卡死 */
            setTimeout(next, 60); /* chunk 50ms 节流余量 */
          }, function (e) { reject(e); });
        })();
      }, function (e) { reject(e); });
    });
  }
  function cfgSaveTxt() {
    var kind = kindOfSub();
    var ta = document.getElementById("txtArea");
    if (!ta) return;
    var text = ta.value;
    var nChunks = Math.max(1, Math.ceil(new TextEncoder().encode(text).length / 300));
    /* 进度提示统一 toast+延迟取元素（上传成功后 cfgRenderSub 重渲=旧 prog 引用作废——
     * 直引 null 前科；toast 是全程可靠的呈现层） */
    toast("上传中 0/" + nChunks + " 块…");
    cfgMsgSet("上传中 0/" + nChunks + " 块…", false);
    g_txtUploading = true;
    cfgTxtSave(kind === "net" ? 0 : 1, text).then(function () {
      g_txtUploading = false;
      toast("本地文本已保存（已切换为本地文本模式）");
      cfgMsgSet("本地文本已保存（已切换为本地文本模式）", false);
      g_txt.text = text;
      g_txt.loaded = true;
      g_cfg.dirty[cfgDirtyKey()] = null;
      setTimeout(function () { cfgRenderSub(); }, 400); /* 重渲回显新状态 */
    }, function (e) {
      g_txtUploading = false;
      toast("保存失败：" + e);
      cfgMsgSet("保存失败：" + e, true);
    });
  }
  /* 本地文本惰性装载（首次切到本地文本/进入本地模式时拉全文；基线=拉取结果）
   * 2026-11-18 用户报障「切过去先显示一段默认文本，然后又加载本地文本，一闪一部分」
   * 三处收口：①装载期 textarea 置灰+占位「正在载入本地文本…」（旧实现空框里显示
   * 「尚未创建本地文本…」默认文案，被当成内容闪一下）；②拉取失败不再冒充空文本
   * （旧实现 text||"" + loaded=true：设备忙时会显示成空文件，误存会清空），改
   * 显式失败态+「重试」钮；③缓存/真值双渲染不再重复拉取（见 cfgRenderSub 同值跳过
   * 与 cfgRenderSubDone 文本复用）。 */
  function cfgLoadLocalText() {
    var kind = kindOfSub();
    var sub = g_cfg.sub; /* 异步回来时子项可能已切走（race：会把旧 kind 内容写进新页） */
    if (g_txt.loading && g_txt.loadingSub === sub) return; /* 同子项已在拉取 */
    g_txt.loading = true;
    g_txt.loadingSub = sub;
    g_txt.loaded = false;
    var ta = document.getElementById("txtArea");
    var rt = document.getElementById("txtRetry");
    if (ta) { ta.disabled = true; ta.placeholder = "正在载入本地文本…"; }
    if (rt) rt.style.display = "none";
    cfgMsgSet("正在载入本地文本…", false);
    cfgTxtOpen(kind === "net" ? 0 : 1).then(function (text) {
      if (g_cfg.sub !== sub) {
        if (g_txt.loadingSub === sub) g_txt.loading = false;
        return;
      }
      g_txt.loading = false;
      var ta2 = document.getElementById("txtArea");
      if (text === null) {
        /* 拉取失败：保留显式失败态（不冒充空文本，不置 loaded） */
        if (ta2) { ta2.value = ""; ta2.disabled = true; ta2.placeholder = "读取失败——设备忙或网络异常，点「重试」"; }
        g_txt.loaded = false;
        var rt2 = document.getElementById("txtRetry");
        if (rt2) rt2.style.display = "";
        cfgMsgSet("本地文本读取失败，请点「重试」", true);
        cfgDirtyRefresh();
        return;
      }
      if (ta2) {
        ta2.disabled = false;
        ta2.placeholder = "尚未创建本地文本——点「从订阅地址拉取」，或直接粘贴内容后保存";
        ta2.value = text || "";
      }
      fitTextareaEl(ta2, 160); /* 内容填充后自适应高度 */
      /* 基线取 textarea 归一后的值：文件是 CRLF，textarea.value 按 HTML 规范归一为 LF，
       * 若用原文做基线会恒判"已修改"→每次保存都整文重传（真机复核实锤）。
       * _mode 钉回渲染时设备模式：用户先切本地、文本后装载完成时保住模式变更的 dirty。 */
      g_txt.text = ta2 ? ta2.value : (text || "");
      g_txt.textKind = kind;
      g_txt.loaded = true;
      g_cfg.dirty[cfgDirtyKey()] = cfgSnapTake();
      cfgMsgSet("", false);
      cfgDirtyRefresh();
    });
  }
  function cfgUploadProgressHook(done, total) {
    cfgMsgSet("上传中 " + done + "/" + total + " 块…", false); /* 常驻行同步真进度 */
  }

  /* ================= 播客源·网站解析下发（订阅网站解析下发方案 §7，2.26.49；2026-12-01 用户改版） =================
   * 交互定案：解析全程走弹窗——左侧=源清单（类别名+URL+逐源状态 ⏳/✓/✗），右侧=选中源的
   * 节目列表（标题+时长）；进度条+结论+「下发到设备」都在弹窗底部闭环。
   * 数据链：NAS /podapi/parse 异步 job → 轮询返回逐源 srcs（含 title）→ done 返回 feeds
   * 结构化结果（eps 只留 t/d 展示字段）→ 下发走 txt kind=4 + podGen 推进判定。 */
  var g_podParse = {
    busy: false,     /* 解析中（防重复提交） */
    job: null,       /* job id */
    text: null,      /* 服务端产出的设备端纯文本（done 后可下发） */
    urls: [],        /* 本轮提交的 URL（左清单骨架） */
    srcs: [],        /* 逐源进度 [{url, ok, eps, err, title?}] */
    feeds: [],       /* done 后逐源展示数据 [{url, ok, title, eps:[{t,d}], err}] */
    sel: -1,         /* 当前选中源下标（右侧节目列表） */
    totalN: 0,
    err: "",
    timer: null,
    open: false      /* 弹窗在屏 */
  };
  function podParseBase() {
    /* §7.1：设备壳（RC_HOST_FROM=device）用注入的 NAS origin；NAS 页=同源。
     * 设备壳注入缺失（旧固件壳页）→ 空串=功能不可用（解析面板整体不显示）。 */
    if (window.RC_NAS_BASE) return window.RC_NAS_BASE;
    if (window.RC_HOST_FROM !== "device" && location.hostname !== g_ip)
      return location.origin;
    return "";
  }
  function podParseMsgSet(msg, isErr) {
    var el = document.getElementById("podParseMsg");
    if (el) {
      el.textContent = msg;
      el.style.color = isErr ? "#e07a6a" : "";
    }
  }
  function podModalMsg(msg, isErr) {
    var el = document.getElementById("ppMsg");
    if (el) {
      el.textContent = msg;
      el.className = "pp-msg" + (isErr ? " err" : "");
    }
  }
  function podBar(pct) {
    var el = document.getElementById("ppBarI");
    if (el) el.style.width = Math.max(0, Math.min(100, pct)) + "%";
  }
  function podModalOpen() {
    g_podParse.open = true;
    g_podParse.feeds = [];
    g_podParse.sel = -1;
    $("ppWrap").style.display = "flex";
    podBar(0);
    podModalMsg("提交解析…", false);
    var pb = document.getElementById("ppPush");
    if (pb) { pb.style.display = "none"; }
    podRenderSrcs();
    var pr = document.getElementById("ppRight");
    if (pr) pr.innerHTML = '<div class="pp-empty">解析中…完成后点左侧源看节目</div>';
  }
  function podModalClose() {
    g_podParse.open = false;
    $("ppWrap").style.display = "none";
    if (g_podParse.busy && g_podParse.job) {
      /* 解析中关闭=取消（job 服务端 TTL 自灭；重解析走 5min 缓存很快） */
      clearTimeout(g_podParse.timer);
      g_podParse.timer = null;
      g_podParse.busy = false;
      g_podParse.job = null;
      podParseMsgSet("已取消解析", false);
    }
  }
  function podRenderSrcs() {
    var el = document.getElementById("ppLeft");
    if (!el) return;
    var srcs = g_podParse.srcs;
    /* 顶部汇总指标（2026-12-01 用户定案）：解析成功源数 + 成功节目总数，随轮询实时刷新 */
    var okN = 0, epN = 0;
    for (var k = 0; k < srcs.length; k++) {
      if (srcs[k] && srcs[k].ok) { okN++; epN += srcs[k].eps || 0; }
    }
    var head = '<div class="sum">成功源 ' + okN + "/" + g_podParse.urls.length +
      " · 节目 " + epN + " 集</div>";
    /* 三态（2026-12-01 用户定案）：服务端逐源串行解析——srcs 按完成序 push，
     * 「正在解析」仅 srcs.length 那一个下标，其余未完成=「排队等待」（不再一律
     * 显示成解析中）。 */
    el.innerHTML = head + g_podParse.urls.map(function (u, i) {
      var s = srcs[i] || null;
      var title, cnt, cntCls, icon;
      if (s) {
        title = s.ok ? s.title : "解析失败";
        /* 逐源自证（2026-12-01 用户质疑「秒成功是否有问题」）：真实拉取显示耗时，
         * 缓存命中显式标注——5 分钟内重复解析同 URL 直接复用结果（方案 §6.2 定案） */
        var src = s.cached ? " · 缓存" : (typeof s.ms === "number" ? " · " + (s.ms / 1000).toFixed(1) + "s" : "");
        cnt = s.ok ? ("节目 " + (s.eps || 0) + " 集" + src) : (s.err || "解析失败");
        cntCls = s.ok ? "pp-n" : "pp-n bad";
        icon = s.ok ? '<span class="pp-st ok">✓</span>' : '<span class="pp-st bad">✗</span>';
      } else if (i === srcs.length) {
        title = "解析中…";
        cnt = "解析中…";
        cntCls = "pp-n run";
        icon = '<span class="pp-st run">⏳</span>';
      } else {
        title = "排队等待";
        cnt = "排队等待";
        cntCls = "pp-n run";
        icon = '<span class="pp-st run">·</span>';
      }
      return '<div class="pp-src' + (i === g_podParse.sel ? " on" : "") + '" data-pi="' + i + '">' +
        '<div class="pp-t">' + icon + escH(title) + "</div>" +
        '<div class="pp-u">' + escH(u) + "</div>" +
        '<div class="' + cntCls + '">' + escH(cnt) + "</div></div>";
    }).join("");
    Array.prototype.forEach.call(el.querySelectorAll(".pp-src"), function (row) {
      row.onclick = function () { podSelectSrc(+row.getAttribute("data-pi")); };
    });
  }
  function podSelectSrc(i) {
    if (i < 0 || i >= g_podParse.feeds.length) return;
    g_podParse.sel = i;
    podRenderSrcs();
    var el = document.getElementById("ppRight");
    if (!el) return;
    var f = g_podParse.feeds[i];
    if (!f || !f.ok) {
      el.innerHTML = '<div class="pp-empty">该源解析失败：' + escH((f && f.err) || "未知") + "</div>";
      return;
    }
    el.innerHTML = (f.eps || []).map(function (e) {
      var d = e.d ? (e.d >= 3600 ? Math.floor(e.d / 3600) + ":" + ("0" + Math.floor(e.d % 3600 / 60)).slice(-2) + ":" + ("0" + e.d % 60).slice(-2)
        : Math.floor(e.d / 60) + ":" + ("0" + e.d % 60).slice(-2)) : "";
      return '<div class="pp-ep"><span class="pp-t2">' + escH(e.t) + "</span>" +
        '<span class="pp-d">' + d + "</span></div>";
    }).join("") || '<div class="pp-empty">该源无有效集</div>';
  }
  function podNasFetch(path, opt) {
    /* NAS 解析服务 fetch（/podapi/*）：独立于设备 api()——目标主机不同、错误
     * 语义不同（job 404=进程重启丢了，提示重提）。opt.timeoutMs 缺省 10s。 */
    opt = opt || {};
    var base = podParseBase();
    if (!base) return Promise.resolve(null);
    var ctl = new AbortController();
    var timer = setTimeout(function () { ctl.abort(); }, opt.timeoutMs || 10000);
    return fetch(base + path, {
      method: opt.body !== undefined ? "POST" : "GET",
      body: opt.body,
      headers: opt.body !== undefined ? { "Content-Type": "text/plain" } : {},
      signal: ctl.signal
    }).then(function (r) {
      clearTimeout(timer);
      return r.json().catch(function () { return null; }).then(function (j) {
        return { code: r.status, j: j };
      });
    }).catch(function () {
      clearTimeout(timer);
      return { code: 0, j: null };
    });
  }
  function podParseUrlsOf(text) {
    /* 行→URL 列表：trim/#注释行忽略/去空行（入参=②本地文本内容） */
    var out = [];
    var lines = (text || "").split(/\r?\n/);
    for (var i = 0; i < lines.length; i++) {
      var s = lines[i].trim();
      if (s && s.charAt(0) !== "#") out.push(s);
    }
    return out;
  }
  function podParseStart(text) {
    /* 三概念模型：解析输入=②本地文本（textarea 或下发后态的设备本地文本） */
    if (g_podParse.busy) { podModalMsg("解析进行中…", false); return; }
    var urls = podParseUrlsOf(text);
    if (!urls.length) { podParseMsgSet("②本地文本为空——先同步或手动粘贴 URL", true); return; }
    if (urls.length > 16) { podParseMsgSet("最多 16 条 URL", true); return; }
    if (!podParseBase()) { podParseMsgSet("无法确定解析服务器（请从 NAS 站点或设备壳打开）", true); return; }
    g_podParse.busy = true;
    g_podParse.job = null;
    g_podParse.text = null;
    g_podParse.urls = urls;
    g_podParse.srcs = [];
    g_podParse.totalN = urls.length;
    g_podParse.err = "";
    podModalOpen();
    podNasFetch("/podapi/parse", { body: JSON.stringify({ urls: urls }), timeoutMs: 15000 })
      .then(function (p) {
        if (!g_podParse.open) return; /* 弹窗已关=已取消 */
        if (!p || p.code === 0) { podParseFail("解析服务器不可达"); return; }
        if (p.code === 429) { podParseFail("解析请求过频（每分钟 3 次），稍后再试"); return; }
        if (!p.j || !p.j.ok || !p.j.job) { podParseFail("解析服务拒绝（" + p.code + "）"); return; }
        g_podParse.job = p.j.job;
        podModalMsg("解析中 0/" + g_podParse.totalN + "…", false);
        podBar(4);
        g_podParse.timer = setTimeout(podParsePoll, 1000);
      });
  }
  function podParseFail(msg) {
    g_podParse.busy = false;
    g_podParse.job = null;
    podModalMsg(msg, true);
    podBar(0);
  }
  function podParsePoll() {
    if (!g_podParse.job || !g_podParse.open) return;
    podNasFetch("/podapi/parse?job=" + encodeURIComponent(g_podParse.job), { timeoutMs: 8000 })
      .then(function (p) {
        if (!g_podParse.job || !g_podParse.open) return; /* 已取消 */
        if (!p || p.code === 0) { g_podParse.timer = setTimeout(podParsePoll, 2000); return; }
        if (p.code === 404) { podParseFail("任务已失效（服务器重启）——请重新解析"); return; }
        if (!p.j || !p.j.ok) { podParseFail("查询任务失败（" + p.code + "）"); return; }
        var j = p.j;
        g_podParse.srcs = j.srcs || [];
        podRenderSrcs(); /* 逐源状态实时点亮（⏳→✓/✗） */
        var doneN = j.doneN || 0;
        podBar(g_podParse.totalN ? 4 + 92 * doneN / g_podParse.totalN : 4);
        podModalMsg("解析中 " + doneN + "/" + g_podParse.totalN + "…", false);
        if (j.status === "error") { podParseFail("解析失败：" + (j.err || "未知错误")); return; }
        if (j.status === "done") {
          g_podParse.busy = false;
          g_podParse.text = j.text || "";
          g_podParse.feeds = j.feeds || [];
          if (!g_podParse.text) { podParseFail("解析结果为空"); return; }
          podBar(100);
          var okN = 0, cachedN = 0, firstOk = -1;
          for (var i = 0; i < g_podParse.feeds.length; i++) {
            if (g_podParse.feeds[i].ok) {
              okN++;
              if (g_podParse.feeds[i].cached) cachedN++;
              if (firstOk < 0) firstOk = i;
            }
          }
          podModalMsg("解析完成 " + okN + "/" + g_podParse.totalN + " 源" +
            (cachedN ? "（" + cachedN + " 源命中 5 分钟缓存）" : "") +
            (j.err ? "（" + j.err + "）" : "") + "——确认右侧节目后下发", false);
          var pb = document.getElementById("ppPush");
          if (pb) pb.style.display = "";
          if (firstOk >= 0) podSelectSrc(firstOk); /* 默认展开第一个成功源 */
          else {
            var pr = document.getElementById("ppRight");
            if (pr) pr.innerHTML = '<div class="pp-empty">全部来源解析失败</div>';
          }
          return;
        }
        g_podParse.timer = setTimeout(podParsePoll, 1000);
      });
  }
  function podPrepPush() {
    /* 下发（弹窗底部）：基线 podGen → kind=4 分块上传（1050B/块）→ 轮询 cfg 等
     * podGen 推进（设备导入在 netSvc 任务跑，commit 成功≠导入完成——方案 §7.2 第 5 步） */
    if (!g_podParse.text || g_podParse.busy) return;
    var btn = document.getElementById("ppPush");
    if (btn) btn.classList.add("dis");
    podModalMsg("获取设备基线…", false);
    api("cfg", undefined, { silent: true }).then(function (c) {
      var oldGen = (c && c.podGen) || 0;
      var bytes = new TextEncoder().encode(g_podParse.text).length;
      var nChunks = Math.max(1, Math.ceil(bytes / 1050));
      podModalMsg("下发中 0/" + nChunks + " 块…", false);
      podBar(0);
      var prog = function (done, total) {
        podModalMsg("下发中 " + done + "/" + total + " 块…", false);
        podBar(92 * done / total);
      };
      cfgTxtSave(4, g_podParse.text, prog, 30000, 1050).then(function () {
        podModalMsg("设备导入中…", false);
        podBar(96);
        podPrepWaitGen(oldGen, Date.now() + 60000);
      }, function (e) {
        podModalMsg("下发失败：" + e, true);
        podBar(0);
        if (btn) btn.classList.remove("dis");
      });
    }, function () {
      podModalMsg("获取设备基线失败（设备忙）", true);
      if (btn) btn.classList.remove("dis");
    });
  }
  function podPrepWaitGen(oldGen, deadline) {
    /* podGen 推进轮询（1s）：podGen 只在导入有产出时 ++（代际计数），
     * 失败/空清单不推进 → deadline 到=报「导入未完成」并附 podMsg */
    api("cfg", undefined, { silent: true }).then(function (c) {
      if (!c) {
        if (Date.now() < deadline) { setTimeout(function () { podPrepWaitGen(oldGen, deadline); }, 1500); }
        else podPrepVerdict(null);
        return;
      }
      if ((c.podGen || 0) !== oldGen) { podPrepVerdict(c); return; }
      if (Date.now() < deadline) { setTimeout(function () { podPrepWaitGen(oldGen, deadline); }, 1000); }
      else podPrepVerdict(c);
    });
  }
  function podPrepVerdict(c) {
    var ok = !!(c && c.podLastOk);
    var msg = ok ? ("下发完成：" + (c.podMsg || "导入成功"))
                 : "导入未完成：" + ((c && c.podMsg) || "设备无回执，稍后在设备上查看");
    podModalMsg(msg, !ok);
    podBar(ok ? 100 : 0);
    toast(msg);
    var btn = document.getElementById("ppPush");
    if (btn) { btn.style.display = "none"; }
    if (ok) {
      /* 成功：1s 后重渲回 ①②③ 配置态（③ 行小字刷新为新的设备状态） */
      setTimeout(function () { cfgRenderSub(); }, 1000);
    }
  }

  /* ================= 配置页二期：网收目录 / FM 台名 / WebDAV（方案 §5） ================= */
  /* 二合一语义：订阅源=整个 ConfigStore 目录，手工台与订阅台同一列表统一编辑（方案 §2） */
  var g_nc = { cats: [], ver: { epoch: 0, gen: 0 }, cat: 0, catName: "", stn: [], stnOff: 0, stnEof: true };
  var g_fmn = { rev: 0, total: 0, list: [], builtin: false };
  var g_fmnText = ""; /* 台名表纯文本基线（未改动判定） */
  var g_aliasClearArmed = false; /* 清空全部频率别名二击确认 */
  /* 节目清单纯文本编辑器状态机（2026-11-15 用户定案全量替换语义） */
  var g_pst = { st: "idle", text: "", tries: 0, devCounts: null, armed: false };
  /* 设备 ConfigTypes.h CFG_BAND_MAX=19：band 19=ALL（全频扫描伪波段）不存预置，
   * 节目清单必须跳过（ALL 无持久文件，不是存储波段；2.26.49 已支持 band=19 运行态分页）。 */
  var RC_CFG_BAND_MAX = 19;
  /* 天气城市（配置页）：当前真实名 + 搜索结果 + 选中态 */
  var g_city = { name: "", selLabel: "", results: [], timer: null, q: "" };
  var g_wdHas = false;
  var g_wdPwdSet = false; /* WebDAV 密码已设置态（凭据节 placeholder 用；设备只回 pwdSet 不回密码） */

  function loadNetIdx(keepCat) {
    api("netidx").then(function (j) {
      if (!j) return;
      g_nc.cats = j.cats || [];
      g_nc.ver = { epoch: j.epoch || 0, gen: j.gen || 0 };
      var found = null;
      for (var i = 0; i < g_nc.cats.length; i++)
        if (g_nc.cats[i].id === g_nc.cat) { found = g_nc.cats[i]; break; }
      if (!found || !keepCat) {
        found = g_nc.cats[0] || null;
        g_nc.cat = found ? found.id : 0;
        g_nc.catName = found ? found.name : "";
      }
      renderNcCats();
      loadNetStn();
    });
  }
  function loadNetStn() {
    if (!g_nc.cat) { $("ncList").innerHTML = '<span class="sec">空目录</span>'; $("ncStnHead").textContent = ""; return; }
    api("netstn?cat=" + g_nc.cat + "&off=0").then(function (j) {
      if (!j) return;
      g_nc.stn = j.st || [];
      g_nc.stnOff = j.off || 0;
      g_nc.stnEof = !!j.eof;
      renderNcList();
    });
  }
  function renderNcCats() {
    var el = $("ncCats");
    el.innerHTML = g_nc.cats.map(function (c) {
      return '<div class="strow' + (c.id === g_nc.cat ? " play" : "") + '" data-id="' + c.id +
        '" data-name="' + escH(c.name) + '"><span class="nm1">' + escH(c.name) +
        ' <span class="cnt">(' + c.count + ')</span></span>' +
        '<span class="go"><button class="ncbtn" data-a="ren" data-id="' + c.id + '">✏</button>' +
        '<button class="ncbtn" data-a="del" data-id="' + c.id + '">🗑</button></span></div>';
    }).join("") || '<span class="sec">暂无分类</span>';
    Array.prototype.forEach.call(el.querySelectorAll(".strow"), function (row) {
      row.onclick = function (ev) {
        if (ev.target && ev.target.classList && ev.target.classList.contains("ncbtn")) return;
        g_nc.cat = +row.getAttribute("data-id");
        g_nc.catName = row.getAttribute("data-name");
        renderNcCats();
        loadNetStn();
      };
    });
    Array.prototype.forEach.call(el.querySelectorAll(".ncbtn"), function (b) {
      b.onclick = function (ev) {
        ev.stopPropagation();
        var id = +b.getAttribute("data-id"), a = b.getAttribute("data-a");
        var hit = null;
        for (var i = 0; i < g_nc.cats.length; i++) if (g_nc.cats[i].id === id) { hit = g_nc.cats[i]; break; }
        if (a === "ren") {
          var nm = prompt("改分类名", hit ? hit.name : "");
          if (nm && nm.trim())
            ncWrite("netcat", { act: "rename", id: id, name: nm.trim(), epoch: g_nc.ver.epoch, gen: g_nc.ver.gen });
        } else {
          if (!confirm("删除分类「" + (hit ? hit.name : id) + "」？非空类将被要求确认删除。")) return;
          ncWrite("netcat", { act: "del", id: id, confirm: true, epoch: g_nc.ver.epoch, gen: g_nc.ver.gen });
        }
      };
    });
  }
  function renderNcList() {
    $("ncStnHead").textContent = "分类：" + g_nc.catName + "（本页 " + g_nc.stn.length + " 条）";
    var el = $("ncList");
    el.innerHTML = g_nc.stn.map(function (s, i) {
      return '<div class="strow"><div class="nm2"><span class="nm1">' + escH(s.name || "(无名)") +
        '</span><span class="fsub">' + escH(s.url || "") + '</span></div>' +
        '<span class="go"><button class="ncbtn" data-i="' + i + '" data-a="ed">✏</button>' +
        '<button class="ncbtn" data-i="' + i + '" data-a="up">▲</button>' +
        '<button class="ncbtn" data-i="' + i + '" data-a="dn">▼</button>' +
        '<button class="ncbtn" data-i="' + i + '" data-a="rm">🗑</button></span></div>';
    }).join("") || '<span class="sec">本类暂无台</span>';
    Array.prototype.forEach.call(el.querySelectorAll(".ncbtn"), function (b) {
      b.onclick = function () {
        var i = +b.getAttribute("data-i"), a = b.getAttribute("data-a"), s = g_nc.stn[i];
        if (a === "ed") {
          var nm = prompt("台名", s.name || "");
          if (!nm || !nm.trim()) return;
          var url = prompt("播放 URL（http/https）", s.url || "");
          if (!url || !url.trim()) return;
          ncWrite("netstn", { act: "set", cat: g_nc.cat, idx: i, name: nm.trim(), url: url.trim(), status: s.status, epoch: g_nc.ver.epoch, gen: g_nc.ver.gen });
        } else if (a === "rm") {
          if (!confirm("删除「" + (s.name || s.url) + "」？")) return;
          ncWrite("netstn", { act: "del", cat: g_nc.cat, idx: i, epoch: g_nc.ver.epoch, gen: g_nc.ver.gen });
        } else {
          var dir = a === "up" ? -1 : 1;
          if (i + dir < 0 || i + dir >= g_nc.stn.length) return;
          ncWrite("netstn", { act: "move", cat: g_nc.cat, idx: i, dir: dir, epoch: g_nc.ver.epoch, gen: g_nc.ver.gen });
        }
      };
    });
  }
  function ncWrite(path, body) {
    api(path, JSON.stringify(body)).then(function (j) {
      if (j) toast("已保存");
      loadNetIdx(true); /* 成功/失败都重拉：CAS 版本推进 + 409 后自愈（方案 §4 约定） */
    });
  }

  function setFmNamesMsg(text, err) {
    var el = document.getElementById("fmNamesMsg");
    if (!el) return;
    el.textContent = text || "";
    el.style.color = err ? "#e07a6a" : "#7ec97e";
  }
  function loadFmNames() {
    /* localStorage 缓存秒开：上次整表文本直接进 textarea，后台再刷新 */
    var keep = null;
    try { keep = JSON.parse(localStorage["rc_fmn_" + g_ip] || "null"); } catch (e) {}
    if (keep && typeof keep.text === "string") {
      var ta0 = document.getElementById("fmNamesArea");
      if (ta0) ta0.value = keep.text;
      g_fmnText = keep.text;
      var bn0 = document.getElementById("fmNamesBanner");
      if (bn0) bn0.textContent = "缓存载入（" + (keep.total || "?") + " 条），正在刷新…";
    }
    /* 分页拉全（页宽 12；内置表 67 条=6 页）→ 转成纯文本（每行 `频率 MHz,台名`） */
    var acc = [], off = 0, total = 0, builtin = false, rev = 0, tries = 0;
    var ta0 = document.getElementById("fmNamesArea");
    if (ta0) { ta0.disabled = true; ta0.value = ""; } /* 载入态禁用（用户定案：就绪才可用） */
    var rt0 = document.getElementById("fmNamesRetry");
    if (rt0) rt0.style.display = "none";
    g_listLoading++; /* 装载期暂停状态轮询：单客户端通道让给列表小包 */
    (function next() {
      api("fmnames?off=" + off).then(function (j) {
        if (!j) {
          if (++tries < 3) { setTimeout(next, 1200); return; }
          g_listLoading--;
          if (ta0) ta0.disabled = true;
          if (rt0) rt0.style.display = "";
          setFmNamesMsg("读取失败（设备忙）", true);
          pollNow();
          return;
        }
        rev = j.rev || 0;
        total = j.total || 0;
        builtin = !!j.builtin;
        var page = j.list || [];
        acc = acc.concat(page);
        off = acc.length;
        if (off < total && page.length) { setTimeout(next, 60); return; }
        g_fmn.rev = rev;
        g_fmn.total = total;
        g_fmn.list = acc;
        g_fmn.builtin = builtin;
        var lines = acc.map(function (f) {
          /* 与波段范围同口径：<30MHz 用 kHz（AM/SW 自然），FM 用 MHz */
          var fq = f.khz < 30000 ? (f.khz + " kHz") : ((f.khz / 1000).toFixed(1) + " MHz");
          return fq + "," + (f.name || "");
        });
        var ta = document.getElementById("fmNamesArea");
        if (ta) ta.value = lines.join("\n");
        if (ta) ta.disabled = false;
        fitTextareaEl(ta, 160); /* 内容填充后自适应高度 */
        g_fmnText = ta ? ta.value : lines.join("\n");
        try { localStorage["rc_fmn_" + g_ip] = JSON.stringify({ t: Date.now(), text: g_fmnText, total: total, builtin: builtin }); } catch (e) {}
        var bn = document.getElementById("fmNamesBanner");
        if (bn) {
          bn.textContent = builtin
            ? "当前显示内置台名表（" + total + " 条）。保存后转为用户表，之后不再自动回退；清空后保存=恢复内置表。"
            : "当前为用户表（" + total + " 条）。清空后保存=恢复内置表。";
        }
        setFmNamesMsg("", false);
        g_listLoading--;
        pollNow(); /* 装载完补一拍状态 */
      });
    })();
  }
  /* 纯文本整表保存：走 txt/begin-chunk-commit kind=2（设备端 rcFmNamesParse 解析） */
  function fmNamesSave() {
    var ta = document.getElementById("fmNamesArea");
    if (!ta) return;
    var text = ta.value;
    if (text === g_fmnText) { setFmNamesMsg("没有需要保存的修改", false); return; }
    setFmNamesMsg("保存中…", false);
    g_txtUploading = true; /* 上传期状态轮询降频（互审 P2-6） */
    cfgTxtSave(2, text, function (done, total) {
      setFmNamesMsg("上传中 " + done + "/" + total + " 块…", false);
    }).then(function (j) {
      g_txtUploading = false;
      if (!j) { setFmNamesMsg("保存失败（设备拒绝或忙，详见 toast）", true); return; }
      var n = j.n || 0;
      toast("台名表已保存（" + n + " 条）");
      setFmNamesMsg("已保存（" + n + " 条）", false);
      g_fmnText = text;
      /* 缓存同步为新表：否则 loadFmNames 的缓存秒开会先闪旧内容 */
      try { localStorage["rc_fmn_" + g_ip] = JSON.stringify({ t: Date.now(), text: text, total: n, builtin: false }); } catch (e) {}
      loadFmNames(); /* 回读规范化后的整表 */
    }, function (e) {
      toast("保存失败：" + e);
      setFmNamesMsg("保存失败：" + e, true);
    });
  }
  /* 清空用户表 → 设备读侧回落内置表（与门户导出兜底同语义） */
  function fmNamesReset() {
    if (!confirm("恢复内置台名表？（清空当前用户表）")) return;
    setFmNamesMsg("恢复中…", false);
    cfgTxtSave(2, "", function (done, total) {
      setFmNamesMsg("上传中 " + done + "/" + total + " 块…", false);
    }).then(function (j) {
      if (!j) { setFmNamesMsg("恢复失败（设备拒绝或忙）", true); return; }
      toast("已恢复内置台名表");
      setFmNamesMsg("已恢复内置台名表", false);
      try { localStorage.removeItem("rc_fmn_" + g_ip); } catch (e) {} /* 内置表文本未知，禁用缓存秒开走真值 */
      loadFmNames();
    }, function (e) {
      setFmNamesMsg("恢复失败：" + e, true);
    });
  }

  /* 清空全部频率别名（最小管理；两击确认，不做列表页） */
  function fmAliasClearClick() {
    var msg = document.getElementById("fmAliasMsg");
    if (!g_aliasClearArmed) {
      g_aliasClearArmed = true;
      if (msg) msg.textContent = "再点一次确认——将删除全部自定义频率名";
      toast("再点一次确认清空频率别名");
      return;
    }
    g_aliasClearArmed = false;
    if (msg) msg.textContent = "清空中…";
    api("freqalias/clear", JSON.stringify({ confirm: 1 })).then(function (j) {
      if (!j) { if (msg) msg.textContent = "清空失败"; return; }
      /* 复用改名的 session+rev 应用确认：设备 Radio 缓存刷新后再报“已清空” */
      g_aliasPending = { session: j.session, rev: j.rev, clearAll: true, t: Date.now() };
      if (msg) msg.textContent = "已提交，等待设备应用…";
      toast("清空已提交，正在同步");
      pollNow();
    });
  }

  function loadWdav() {
    api("webdav").then(function (j) {
      if (!j) return;
      g_wdHas = !!j.has;
      g_wdPwdSet = !!j.pwdSet;
      $("wdUrl").value = j.url || "";
      $("wdUser").value = j.user || "";
      $("wdPwd").value = "";
      $("wdPwd").placeholder = j.pwdSet ? "已设置——输入新密码可修改" : "pwd";
      $("wdDir").value = j.dir || "";
    });
  }

  function cfgEdLoadAll() {
    /* IA 重构 v2.1：按当前子项分派数据加载（旧平铺三卡的 loadNetIdx/loadFmNames
     * 引用已删元素 ncCats/ncList——仅保留 loadWdav（WebDAV 子项模板仍含 wdUrl 等）） */
    if (g_cfg.sub === "webdav") loadWdav();
    else if (g_cfg.sub === "fmname") loadFmNames();
    else if (g_cfg.sub === "ota" || g_cfg.sub === "city") loadCfg();
  }

  /* ================= WebDav Tab 真形化（docs/远程控制WebDAV页签方案.md §7） =================
   * 左列=目录导航（上级/根/下级），右列=文件列表=播放队列（点播从选中项连播到底，
   * 自动续播由设备端 WebDavUI 引擎承担，wd.cur 随 status 秒级上报驱动高亮）。 */
  function wdFailTxt(rc) {
    var m = {
      "-100": "未配置服务器", "-101": "路径过长", "-102": "未配置或配置无效",
      "-105": "域名解析失败（建议填 IP）", "-107": "连接服务器超时", "-108": "请求发送失败",
      "-109": "设备内存不足", "-110": "服务器响应异常", "-111": "响应格式异常",
      "-114": "https 连接失败", "-115": "内存不足（https 播放中浏览受限）",
      "-116": "WiFi 连接超时", "-117": "服务器响应被压缩，暂不支持",
      "-401": "用户名或密码错误", "-402": "服务器要求 Digest 认证，暂不支持"
    };
    return m[String(rc)] || ("网络异常(" + rc + ")");
  }
  function wdResetList() {
    g_wd.dirs = []; g_wd.files = []; g_wd.total = 0;
  }
  function wdFetchPages() {
    /* gen 变化后的全量重拉：off=0 起 eof 前每页 24 条自动续拉（最多 256 条/11 页）。
     * busy 响应=设备目录正被重建（真机实锤：点播跳页后 davCreate 重载窗内的 ls
     * 会带旧 gen+空 list——照单全收会把列表清空且 gen 相同后不再重取=永空），
     * 处理：不清旧列表、1.5s 后原地重试；请求失败置 gen=-1 让下轮 status 重触发。 */
    g_wd.pulling = true;
    (function next(off, wiped) {
      api("wd/ls?off=" + off).then(function (j) {
        if (!j) {
          g_wd.pulling = false;
          g_wd.gen = -1; /* 下轮 status 轮询重触发全量拉取 */
          renderLeft(); renderRight();
          return;
        }
        if (j.cfg === false) {
          g_wd.pulling = false;
          g_wd.cfg = false;
          renderLeft(); renderRight();
          return;
        }
        g_wd.cfg = true;
        if (j.busy) {
          setTimeout(function () { next(off, wiped); }, 1500);
          return;
        }
        if (!wiped) { wdResetList(); wiped = true; }
        g_wd.dirName = j.dirName || "";
        g_wd.total = j.total || 0;
        var list = j.list || [];
        if (list.length) g_wd.everLoaded = true; /* 见过真数据（§首载自愈界碑） */
        for (var i = 0; i < list.length; i++)
          (list[i].d ? g_wd.dirs : g_wd.files).push(list[i]);
        renderLeft();
        renderRight();
        if (!j.eof && list.length) next(off + list.length, wiped);
        else g_wd.pulling = false;
      });
    })(0, false);
  }
  function pollWd(st) {
    /* status 1s 轮询的 wd 块 = 刷新状态机唯一载体（方案 §5.4/§7）；
     * 仅 WebDav Tab 活跃时消费（其它 Tab 不发 ls 请求） */
    if (g_tab !== "pod") return;
    var w = st ? st.wd : null;
    if (!w) { /* null=未配置（或旧固件无 wd 块） */
      if (g_wd.cfg !== false) { g_wd.cfg = false; renderLeft(); renderRight(); }
      return;
    }
    g_wd.cfg = true;
    g_wd.busy = !!w.busy;
    g_wd.fail = w.fail || 0;
    if (!w.busy) g_wd.pendingName = ""; /* 设备已不忙：行内转圈必收（stale 拒自愈） */
    if (!g_wd.pulling) {
      if (w.gen !== g_wd.gen) {
        g_wd.gen = w.gen;
        wdFetchPages(); /* gen 只在加载完成（busy 已同锁清除）时变化，不会撞 busy */
      } else {
        /* 高亮/头部随 status 刷新走 renderRight()；这里处理首载自愈（§4 D3）：
         * ①gen==0 从未加载 → reload（设备按 cfgDir/根拉初始目录）；
         * ②真机 2026-11-14 用户报「加载不出来」实锤：设备浏览态可能停在某空目录
         *   （如上批测试残留「小说」total=0）——页面刚打开且从未见过任何数据
         *   （everLoaded=false）时也自愈，且用 nav root（reload 会重进同一空目录）；
         *   用户主动导航进空目录的场景有 everLoaded 兜底不会误跳根。 */
        var emptyPage = !g_wd.dirs.length && !g_wd.files.length;
        if (w.gen === 0 && emptyPage && !w.busy && !w.fail &&
            Date.now() - g_wd.healAt > 5000) {
          g_wd.healAt = Date.now();
          api("wd/nav", JSON.stringify({ act: "reload" }));
        } else if (!g_wd.everLoaded && emptyPage && !w.busy && !w.fail &&
                   !w.total && Date.now() - g_wd.healAt > 5000) {
          g_wd.healAt = Date.now();
          api("wd/nav", JSON.stringify({ act: "root" }));
        }
      }
    }
  }
  function wdNav(body) {
    api("wd/nav", JSON.stringify(body)).then(function (j) {
      if (j) { g_wd.busy = true; renderLeft(); renderRight(); } /* 202 受理，轮询等 gen */
    });
  }

  /* ================= 设备记忆与发现 ================= */
  /* online 传 undefined = 保留既有状态（进入已探测设备时用）；显式传布尔则覆盖 */
  function rememberDev(ip, name, fw, online) {
    var hit = null;
    for (var i = 0; i < g_devs.length; i++) if (g_devs[i].ip === ip) { hit = g_devs[i]; break; }
    if (!hit) {
      hit = { ip: ip, name: name || "", fw: fw || "", online: !!online, chk: false };
      g_devs.unshift(hit);
    } else if (online !== undefined) {
      hit.online = !!online; hit.chk = false; hit.vgen = (hit.vgen || 0) + 1;
    }
    if (name) hit.name = name;
    if (fw) hit.fw = fw;
    if (g_devs.length > 12) g_devs.length = 12;
    localStorage.rc_devices = JSON.stringify(g_devs);
  }
  function renderCircles() {
    var el = $("circles");
    if (!g_devs.length) {
      el.innerHTML = '<div class="sec" style="padding:20px 0">暂无设备——点上方扫描，或手动添加 IP</div>';
      return;
    }
    el.innerHTML = g_devs.map(function (d, i) {
      var cls = d.chk ? " chk" : (d.online ? "" : " off");
      var stt = d.chk ? "chk" : (d.online ? "on" : "off");
      var txt = d.chk ? "检测中" : (d.online ? "在线" : "离线");
      return '<div class="circ' + cls + '" data-i="' + i + '">' +
        '<span class="ic">📻</span><span class="n">' + escH(d.name || "MyRadio") + "</span>" +
        '<span class="m">' + d.ip + "</span>" +
        '<span class="st ' + stt + '">' + txt + "</span></div>";
    }).join("");
    Array.prototype.forEach.call(el.querySelectorAll(".circ"), function (b) {
      b.onclick = function () {
        var d = g_devs[+b.getAttribute("data-i")];
        if (d.chk) { toast("正在检测设备，请稍候"); return; }
        if (d.online) { enterDevice(d.ip, d.name); return; }
        /* 离线设备不直接进入（2026-11-17 用户定案「离线怎么能点进去」）：
         * 现场探测一次，通了才进（顺便自愈扫描误判），不通就地提示。 */
        var ip = d.ip, nm = d.name;
        var gen = (d.vgen = (d.vgen || 0) + 1);
        d.chk = true;
        renderCircles();
        probeDev(ip, 1500, function (r) {
          if (d.vgen !== gen) return; /* 期间有更新一轮（扫描/重扫）接手，丢弃旧结论 */
          d.chk = false;
          d.online = !!r;
          if (r) { d.name = r.name; d.fw = r.fw; }
          localStorage.rc_devices = JSON.stringify(g_devs);
          if (r) { enterDevice(ip, r.name || nm); return; }
          if (g_scr === "dev") renderCircles();
          toast("设备离线，无法连接");
        });
      };
    });
  }
  function scanBase() {
    var ip = /^\d{1,3}(\.\d{1,3}){3}$/.test(h) && !hostIsDev ? h
      : (g_devs.length ? g_devs[0].ip : g_ip);
    var m = /^(\d{1,3}\.\d{1,3}\.\d{1,3})\./.exec(ip);
    return m ? m[1] : "192.168.68";
  }
  $("btnMan").onclick = function () {
    var ip = $("manIp").value.trim();
    if (!/^\d{1,3}(\.\d{1,3}){3}$/.test(ip)) return toast("输入合法 IP");
    /* 手动添加同走真探测：只有验证通过（ok:true）才进入——旧实现响应非 ok 也照样
     * 进主页，等于绕开发现页的在线门（2026-11-17 一并收口） */
    probeDev(ip, 2500, function (r) {
      if (!r) { toast("该 IP 无应答（远程控制未开启？）"); return; }
      rememberDev(ip, r.name, r.fw, true);
      enterDevice(ip, r.name);
    });
  };

  /* ================= 音量 ================= */
  function volSend(v) {
    var now = Date.now();
    if (now - g_lastWrite < 600) return;
    g_lastWrite = now;
    api("vol", JSON.stringify({ v: v }));
  }
  $("vol").addEventListener("input", function (e) {
    $("volTxt").textContent = e.target.value;
    clearTimeout(g_volTimer);
    g_volTimer = setTimeout(function () { volSend(+e.target.value); }, 650);
  });
  $("vol").addEventListener("change", function (e) { volSend(+e.target.value); });
  /* （2026-11-18 D2 播放器卡片：−/＋ 按钮移除，音量改紧凑滑条 V1） */

  /* ================= 播放进度条（2026-11-18 进度条批） =================
   * 数据：status net.pos（已播秒）/ net.dur（文件总时长秒，0=直播）/ net.seek（可定位）。
   * 交互：点/拖进度条 → 松手 POST net/seek {sec} → 设备 seek 成功后 playSeconds 重同步；
   * 松手后 1.5s 内保持乐观位置（g_seek.holdUntil），防状态回包把滑块拉回旧位置。 */
  var g_seek = { drag: false, ratio: 0, dur: 0, holdUntil: 0 };
  function fmtClock(sec) {
    sec = Math.max(0, Math.round(sec || 0));
    var h = Math.floor(sec / 3600), m = Math.floor((sec % 3600) / 60), s = sec % 60;
    function p(x) { return x < 10 ? "0" + x : "" + x; }
    return h ? h + ":" + p(m) + ":" + p(s) : m + ":" + p(s);
  }
  function seekPaint(ratio) {
    var pct = Math.max(0, Math.min(1, ratio)) * 100;
    var f = document.getElementById("seekFill"), t = document.getElementById("seekThumb");
    if (f) f.style.width = pct + "%";
    if (t) t.style.left = pct + "%";
  }
  function updateSeekRow(st) {
    var row = document.getElementById("seekRow");
    if (!row) return;
    var net = st && st.net ? st.net : null;
    var dur = net && net.dur ? +net.dur : 0;
    var show = !!net && dur > 0 && (st.src === "net" || st.src === "dlna");
    row.style.display = show ? "" : "none";
    if (!show) { g_seek.dur = 0; return; }
    g_seek.dur = dur;
    if (g_seek.drag) return;              /* 拖动中由手指驱动 */
    if (Date.now() < g_seek.holdUntil) return; /* 松手后等设备追平 */
    var pos = Math.max(0, +net.pos || 0);
    if (pos > dur) pos = dur;
    document.getElementById("posTxt").textContent = fmtClock(pos);
    document.getElementById("durTxt").textContent = fmtClock(dur);
    seekPaint(pos / dur);
    document.getElementById("seekBuf").style.width = (net.seek ? 100 : 0) + "%";
  }
  (function bindSeek() {
    var track = document.getElementById("seekTrack");
    if (!track) return;
    function ratioOf(ev) {
      var r = track.getBoundingClientRect();
      var x = (ev.touches ? ev.touches[0].clientX : ev.clientX) - r.left;
      return Math.max(0, Math.min(1, x / r.width));
    }
    function down(ev) {
      if (!g_seek.dur) return;
      g_seek.drag = true;
      g_seek.ratio = ratioOf(ev);
      seekPaint(g_seek.ratio);
      document.getElementById("posTxt").textContent = fmtClock(g_seek.ratio * g_seek.dur);
      ev.preventDefault();
    }
    function move(ev) {
      if (!g_seek.drag) return;
      g_seek.ratio = ratioOf(ev);
      seekPaint(g_seek.ratio);
      document.getElementById("posTxt").textContent = fmtClock(g_seek.ratio * g_seek.dur);
      ev.preventDefault();
    }
    function up() {
      if (!g_seek.drag) return;
      g_seek.drag = false;
      var sec = Math.round(g_seek.ratio * g_seek.dur);
      g_seek.holdUntil = Date.now() + 1500;
      api("net/seek", JSON.stringify({ sec: sec })).then(function (j) {
        if (j) { g_seek.holdUntil = Date.now() + 800; pollNow(); }
        else { g_seek.holdUntil = 0; toast("定位失败"); }
      });
    }
    track.addEventListener("mousedown", down);
    window.addEventListener("mousemove", move);
    window.addEventListener("mouseup", up);
    track.addEventListener("touchstart", down, { passive: false });
    track.addEventListener("touchmove", move, { passive: false });
    track.addEventListener("touchend", up);
  })();

  /* ================= 播放/睡眠/收藏 ================= */
  function setSrc(to) { api("source", JSON.stringify({ to: to })).then(pollNow); }
  /* 播放/暂停（2026-11-17 用户报障「按钮不支持暂停/播放」根修）：api() 以「body 是否
   * 传」区分 GET/POST——原调用漏传 body 发成 GET，设备端 playpause 是 POST-only →
   * 405 静默失败。恒传 "{}" 空对象走 POST */
  $("btnPP").onclick = function () { api("net/playpause", "{}").then(pollNow); };
  $("mbPP").onclick = function () { api("net/playpause", "{}").then(pollNow); }; /* 配置屏迷你条（IA 重排 D3） */
  Array.prototype.forEach.call(document.querySelectorAll("[data-sleep]"), function (b) {
    b.onclick = function () {
      api("sleep", JSON.stringify({ min: +b.getAttribute("data-sleep") })).then(pollNow);
      var m = document.getElementById("sleepMenu");
      if (m) m.style.display = "none"; /* 选完即收（S2 下拉语义） */
    };
  });
  /* 睡眠定时胶囊（收起态）：点击在按钮上方弹出小下拉（D2 卡片方案） */
  (function bindSleepMenu() {
    var chip = document.getElementById("sleepChip");
    var menu = document.getElementById("sleepMenu");
    if (!chip || !menu) return;
    chip.onclick = function (e) {
      e.stopPropagation();
      if (menu.style.display === "none" || !menu.style.display) {
        menu.style.display = "block"; /* 位置由 CSS bottom:100% 锚在胶囊上方（卡片内） */
      } else {
        menu.style.display = "none";
      }
    };
    document.addEventListener("click", function () {
      if (menu.style.display !== "none") menu.style.display = "none";
    });
  })();

  /* ================= 左列渲染（随 Tab 收窄） ================= */
  /* 频段范围显示（用户定案 2026-11-14）：hi<30MHz 用 kHz（LW/MW/SW/业余段惯例），
   * 否则 MHz 一位小数（VHF 64–108 MHz）；整数 MHz 不带小数 */
  function bandRange(lo, hi) {
    if (hi < 30000) return lo + "–" + hi + " kHz";
    function f(v) { var x = v / 1000; return (x % 1 === 0) ? x.toFixed(0) : x.toFixed(1); }
    return f(lo) + "–" + f(hi) + " MHz";
  }

  /* ===== 左列分组折叠（用户定案 2026-11-14）===== */  var g_fold = {};
  try { g_fold = JSON.parse(localStorage.getItem("rcfold") || "{}") || {}; } catch (e) { g_fold = {}; }
  function saveFold() {
    try { localStorage.setItem("rcfold", JSON.stringify(g_fold)); } catch (e) {}
  }
  /* 组头通用后处理：.lsec 挂折叠开关（组键=Tab:组名），下属 .lrow 随态显隐。
   * 三 Tab（net/fm/pod）共用一份——html 构建侧零改动 */
  function applyFolds(el) {
    var cur = null, kids = [];
    function flush() {
      if (!cur) return;
      var folded = !!g_fold[cur.getAttribute("data-fkey")];
      cur.querySelector(".cv").textContent = folded ? "▸" : "▾";
      kids.forEach(function (k) { k.style.display = folded ? "none" : ""; });
    }
    Array.prototype.forEach.call(el.children, function (ch) {
      if (ch.classList && ch.classList.contains("lsec")) {
        flush();
        cur = ch;
        kids = [];
        if (!cur.getAttribute("data-fkey")) {
          cur.setAttribute("data-fkey", g_tab + ":" + cur.textContent.trim()); /* 挂标记须先于加 ▾ */
          var cv = document.createElement("span");
          cv.className = "cv";
          cv.textContent = "▾";
          cur.appendChild(cv);
        }
        cur.onclick = function () {
          var k = this.getAttribute("data-fkey");
          g_fold[k] = !g_fold[k];
          saveFold();
          applyFolds(el);
        };
      } else kids.push(ch);
    });
    flush();
  }

  /* ================= 收藏 Tab（IA 重排；与 renderLeft 同层，作用域可达） ================= */
  var g_favFilter = "all";
  function loadFavs() {
    api("favs").then(function (j) {
      if (!j) { g_fav.err = true; if (g_tab === "fav") renderRight(); return; }
      g_fav.err = false;
      g_fav.list = j.favs || [];
      if (g_tab === "fav") { renderLeft(); renderRight(); }
    });
  }
  function favSrcName(src) {
    if (g_srcs && g_srcs.srcs) {
      for (var i = 0; i < g_srcs.srcs.length; i++)
        if (g_srcs.srcs[i].src === src) return g_srcs.srcs[i].name;
    }
    return "";
  }
  function favRenderLeft() {
    var el = $("leftScroll");
    var radio = g_fav.list.filter(function (f) { return f.type === "radio"; });
    var net = g_fav.list.filter(function (f) { return f.type === "net"; });
    var fh = '<span class="lsec">收藏筛选</span>';
    var groups = [["all", "全部收藏", g_fav.list.length],
                  ["radio", "电台收藏", radio.length],
                  ["net", "网络收藏", net.length]];
    for (var i = 0; i < groups.length; i++) {
      fh += '<button class="lrow' + (g_favFilter === groups[i][0] ? " on" : "") +
        '" data-fg="' + groups[i][0] + '">' + groups[i][1] +
        '<span class="cnt">' + groups[i][2] + "</span></button>";
    }
    el.innerHTML = fh;
    Array.prototype.forEach.call(el.querySelectorAll(".lrow[data-fg]"), function (b) {
      b.onclick = function () {
        g_favFilter = b.getAttribute("data-fg");
        renderLeft();
        renderRight();
      };
    });
  }
  function favRenderRight() {
    var el = $("rightRows");
    var st = g_lastStatus;
    $("moreBtn").style.display = "none";
    if (g_fav.err) {
      $("rHead").textContent = "收藏";
      el.innerHTML = '<div class="sec">收藏不可用（设备忙）</div>' +
        '<div class="strow" data-fretry="1"><span class="nm">↻ 重试</span></div>';
      Array.prototype.forEach.call(el.querySelectorAll(".strow[data-fretry]"), function (b) {
        b.onclick = function () { loadFavs(); };
      });
      return;
    }
    var list = g_fav.list.filter(function (f) {
      return g_favFilter === "all" || f.type === g_favFilter;
    });
    $("rHead").textContent = "收藏 · " + (g_favFilter === "all" ? "全部"
      : g_favFilter === "radio" ? "电台" : "网络") + " · " + list.length + " 条";
    if (!list.length) {
      el.innerHTML = '<div class="sec">暂无收藏——在设备端长按频道或网络台即可收藏</div>';
      return;
    }
    el.innerHTML = list.map(function (f) {
      var play = false;
      if (st) {
        /* 高亮匹配（互审 P0-1 量纲）：favs.band 与 fm.bandId 同为数字 RadioBandId */
        if (f.type === "radio") play = f.khz === st.fm.khz && f.band === st.fm.bandId;
        else play = !!st.net && f.name === st.net.station;
      }
      var nm = f.name || (f.type === "radio" ? (f.khz / 1000).toFixed(1) + " MHz" : "网络收藏");
      var sub = f.type === "radio" ? (f.khz / 1000).toFixed(1) + " MHz" : favSrcName(f.src);
      return '<div class="strow' + (play ? " play" : "") + '" data-fi="' + f.index + '">' +
        '<div class="nm2"><span class="nm1">' + escH(nm) + '</span>' +
        '<span class="fsub">' + escH(sub) + '</span></div>' +
        '<span class="go">' + (play ? "▶ 播放中" : "播放") + "</span></div>";
    }).join("");
    Array.prototype.forEach.call(el.querySelectorAll(".strow[data-fi]"), function (b) {
      b.onclick = function () {
        api("fav/recall", JSON.stringify({ index: +b.getAttribute("data-fi") })).then(function (j) {
          if (j) pollOnce();
        });
      };
    });
  }

  function renderLeft() {
    if (g_scr === "cfg") { cfgRenderNav(); return; } /* 配置屏左列=设置目录（g_tab 保留主页值——IA 重排 v2.1 修正：按屏判定） */
    if (g_tab === "fav") { favRenderLeft(); return; }
    return renderLeftTabs();
  }
  function renderLeftTabs() {
    /* cfg=独立屏（IA 重排），主页四 Tab 无 cfg 值（互审 P1-1 纪律清点） */
    var el = $("leftScroll");
    /* 忙窗偶发超时的统一兜底：失败文案 + 点此重试（重新 loadAll；闭包内函数
     * 不在内联 onclick 作用域——绑定式挂接） */
    var failHtml = '<span class="sec">清单不可用（设备忙）</span>' +
      '<button class="lrow" id="leftRetry">↻ 重试</button>';
    function showFail() {
      el.innerHTML = failHtml;
      $("leftRetry").onclick = function () { loadAll(); };
    }
    if (g_tab === "net") {
      if (!g_srcs) {
        showFail();
        setTimeout(function () { if (g_tab === "net" && !g_srcs) loadAll(); }, 3000); /* 忙窗自动重拉一次 */
        return;
      }
      var html = "";
      Array.prototype.forEach.call(g_srcs.srcs, function (s) {
        html += '<span class="lsec">' + escH(s.name) + "</span>";
        Array.prototype.forEach.call(s.cats, function (c) {
          var key = s.src + ":" + c.v;
          var sel = g_sel.net && g_sel.net.src === s.src && g_sel.net.v === c.v;
          html += '<button class="lrow' + (sel ? " on" : "") + '" data-src="' + s.src +
            '" data-v="' + c.v + '" data-name="' + escH(s.name + "-" + c.name) + '">' +
            escH(c.name) + '<span class="cnt">' + c.count + "</span></button>";
        });
      });
      el.innerHTML = html;
      Array.prototype.forEach.call(el.querySelectorAll(".lrow"), function (b) {
        b.onclick = function () {
          g_sel.net = { src: +b.getAttribute("data-src"), v: +b.getAttribute("data-v"), name: b.getAttribute("data-name") };
          g_off = 0; g_stations = [];
          renderLeft();
          renderRight();
          loadStations();
        };
      });
      if (!g_sel.net && g_srcs.srcs.length && g_srcs.srcs[0].cats.length) {
        var s0 = g_srcs.srcs[0], c0 = s0.cats[0];
        g_sel.net = { src: s0.src, v: c0.v, name: s0.name + "-" + c0.name };
        loadStations();
      }
      applyFolds(el);
    } else if (g_tab === "fm") {
      if (!g_bands) {
        showFail();
        setTimeout(function () { if (g_tab === "fm" && !g_bands) loadAll(); }, 3000);
        return;
      }
      var cur = g_lastStatus && g_lastStatus.fm ? g_lastStatus.fm.band : "";
      var fh = '<span class="lsec">频段列表</span>';
      Array.prototype.forEach.call(g_bands.bands, function (b) {
        /* 高亮判据（2026-11-17）：乐观选中优先（点击即亮，不等设备异步切换）；
         * 无乐观态时跟 status 确认值 */
        var sel = g_fmBandPending >= 0
          ? g_fmBandPending === b.id
          : (g_lastStatus && g_lastStatus.fm && g_lastStatus.fm.band === b.name);
        /* 频段行（用户定案 2026-11-14 三轮：统一两行——第一行名+中文名，第二行范围） */
        fh += '<button class="lrow' + (sel ? " on" : "") + '" data-band="' + b.id + '" data-name="' +
          b.name.replace(/"/g, "&quot;") + '"><div class="nm2"><span class="nm1">' + b.name +
          (b.cn && b.cn !== b.name ? '<span class="cnt inln">' + b.cn + "</span>" : "") +
          '</span><span class="fsub">' + bandRange(b.lo, b.hi) + "</span></div></button>";
      });
      el.innerHTML = fh;
      Array.prototype.forEach.call(el.querySelectorAll(".lrow"), function (b) {
        b.onclick = function () {
          /* 频段切换（用户定案 2026-11-17）：①乐观高亮立即切焦点（无台也切）
           * ②右列立即清空显「正在切换到 X…」防旧段残影 ③fm/band 受理后直接按
           * 目标波段拉预置（band 模式带分页，不受设备异步切换窗口影响）
           * ④目标段 0 台 → 频率回该段默认值（fm/bands 的 def）⑤失败回滚高亮 */
          var id = +b.getAttribute("data-band");
          var bd = null, bl = (g_bands && g_bands.bands) || [];
          for (var i = 0; i < bl.length; i++) if (bl[i].id === id) { bd = bl[i]; break; }
          var myGen = ++g_presetsReqGen;
          g_fmBandPending = id;
          g_presets = [];
          renderLeft();
          renderRight();
          api("fm/band", JSON.stringify({ band: id })).then(function (j) {
            if (myGen !== g_presetsReqGen) return; /* 快速连点：旧波段请求作废 */
            if (!j) { g_fmBandPending = -1; renderLeft(); renderRight(); return; } /* 失败回滚（api 已 toast） */
            function applyList(list) {
              if (myGen !== g_presetsReqGen || g_fmBandPending !== id) return;
              g_presets = list;
              g_presetsBand = bd ? bd.name : null;
              renderRight();
              renderFmSet();
              if (list.length === 0 && bd && bd.def) {
                /* 空预置波段 → 频率回该段默认值（用户定案） */
                api("fm/tune", JSON.stringify({ khz: bd.def })).then(pollNow);
              } else pollNow();
            }
            if (!g_aliasCap && id === 19) {
              /* 旧固件不支持 band=19（ALL 无 ConfigStore 文件）：切段后走无参当前波段 */
              setTimeout(function () {
                if (myGen !== g_presetsReqGen) return;
                api("fm/presets").then(function (j2) {
                  if (myGen !== g_presetsReqGen) return;
                  if (j2) applyList(j2.presets || []);
                });
              }, 450);
              return;
            }
            fetchPresetsBand(id).then(function (res) {
              if (myGen !== g_presetsReqGen) return;
              if (!res.ok) { g_presets = []; renderRight(); toast("预置台加载失败"); pollNow(); return; }
              applyList(res.list);
            });
          });
        };
      });
      applyFolds(el);
    } else if (g_tab === "pod") {
      /* WebDav Tab：左列=标准文件目录平级列表（用户定案 2026-11-14 三轮：
       * 读取中转圈转在「被点击的行」右侧+垂直居中——上级行与目录行同待遇）。 */
      if (g_wd.cfg === false) {
        el.innerHTML = '<span class="lsec">WebDAV</span>' +
          '<span class="sec" style="letter-spacing:0">未配置服务器——顶栏 ⚙ 设备配置里填写 WebDAV 段</span>';
        return;
      }
      var atRoot = !g_wd.dirName;
      var ph = '<span class="lsec">目录</span>';
      /* 行构造器：文字 flex:1 撑开、转圈图标贴行右侧+垂直居中（.lrowwd 统一） */
      function wdRow(html, attrs, spinKey) {
        var spin = g_wd.busy && spinKey && g_wd.pendingName === spinKey
          ? '<span class="wdspin"></span>' : "";
        return '<button class="lrow lrowwd" ' + attrs + '><span class="t">' + html +
          "</span>" + spin + "</button>";
      }
      if (!atRoot && !g_wd.fail)
        ph += wdRow("⬆ 返回上一级", 'data-wact="up"', "__up__");
      if (g_wd.fail) {
        ph += '<span class="sec" style="letter-spacing:0;color:#e07a6a">加载失败：' + wdFailTxt(g_wd.fail) + "</span>" +
          '<button class="lrow" data-wact="reload">↻ 重试</button>';
      } else if (!g_wd.dirs.length && !g_wd.files.length && !g_wd.busy) {
        ph += '<span class="sec" style="letter-spacing:0">空目录（无子目录；音频文件看右列）</span>';
      } else {
        for (var wi = 0; wi < g_wd.dirs.length; wi++) {
          var wdd = g_wd.dirs[wi];
          ph += wdRow("📁 " + escH(wdd.n), 'data-widx="' + wdd.i + '" data-nm="' + escH(wdd.n) + '"', wdd.n);
        }
        if (!g_wd.dirs.length)
          ph += '<span class="sec" style="letter-spacing:0">无子目录（音频文件在右列）</span>';
      }
      el.innerHTML = ph;
      Array.prototype.forEach.call(el.querySelectorAll(".lrow[data-widx]"), function (b) {
        b.onclick = function () {
          g_wd.pendingName = b.getAttribute("data-nm") || "";
          g_wd.busy = true; /* 乐观置位：点击即转（202 失败由轮询回写自愈） */
          wdNav({ idx: +b.getAttribute("data-widx") });
          renderLeft();
        };
      });
      Array.prototype.forEach.call(el.querySelectorAll(".lrow[data-wact]"), function (b) {
        b.onclick = function () {
          if (b.getAttribute("data-wact") === "up") {
            g_wd.pendingName = "__up__"; /* 上级行同待遇：点击即转 */
            g_wd.busy = true;
          }
          wdNav({ act: b.getAttribute("data-wact") });
          renderLeft();
        };
      });
      applyFolds(el);
    }
  }

  /* ================= 配置页（IA 重构 2026-11-15：三组导航+子项内容+dirty） ================= */
  var CFG_GROUPS = [
    { id: "src", name: "内容源", subs: [
      { id: "netradio", name: "网络收音机源" },
      { id: "podcast", name: "播客源" },
      { id: "webdav", name: "WebDAV" } ] },
    { id: "radio", name: "收音机", subs: [
      { id: "preset", name: "节目清单" },
      { id: "fmname", name: "频率名称" } ] },
    { id: "sys", name: "系统", subs: [
      { id: "ota", name: "固件与 OTA" },
      { id: "city", name: "天气城市码" },
      { id: "backup", name: "备份与重启" },
      { id: "wifi", name: "WiFi 配置" } ] }
  ];
  /* 大文本编辑器状态（kind=net|pod；chunk 上传会话） */
  var g_txt = { kind: "", textKind: "", lastSub: "", busy: false, total: 0, text: "", snap: "", loaded: false, loading: false, loadingSub: "" };
  /* 大文本上传期降频状态轮询（单客户端 RC 服务：1s status 与 chunk 抢通道，
   * 真机 37 块上传被拖到 30s+；上传期 3s 一拍，结束恢复 1s） */
  var g_txtUploading = false;

  function cfgSubMeta(subId) {
    for (var gi = 0; gi < CFG_GROUPS.length; gi++) {
      var g0 = CFG_GROUPS[gi];
      for (var si = 0; si < g0.subs.length; si++)
        if (g0.subs[si].id === subId) return { group: g0, sub: g0.subs[si] };
    }
    return null;
  }
  function cfgRenderNav() {
    var el = $("cfgNav");
    var html = "";
    for (var gi = 0; gi < CFG_GROUPS.length; gi++) {
      var g0 = CFG_GROUPS[gi];
      html += '<span class="lsec">' + escH(g0.name) + "</span>";
      for (var si = 0; si < g0.subs.length; si++) {
        var s0 = g0.subs[si];
        var on = g_cfg.group === g0.id && g_cfg.sub === s0.id;
        html += '<button class="lrow' + (on ? " cnav-on" : "") + '" data-cg="' + g0.id +
          '" data-cs="' + s0.id + '">' + escH(s0.name) + "</button>";
      }
    }
    el.innerHTML = html;
    Array.prototype.forEach.call(el.querySelectorAll(".lrow[data-cs]"), function (b) {
      b.onclick = function () {
        /* dirty 守卫暂不阻断导航（表单节保存钮已有 dirty 门控；切换丢改动由
         * 用户自担——与主流配置页一致，后续可加未保存提示弹窗） */
        g_cfg.group = b.getAttribute("data-cg");
        g_cfg.sub = b.getAttribute("data-cs");
        g_cfgMsg = { text: "", err: false }; /* 换子项=清上一节保存回执 */
        renderLeft();
        cfgRenderSub();
      };
    });
  }
  /* dirty 门控（互审范式 2）：每节初值快照+变更检测，保存钮 dirty 才亮。
   * modeOverride：异步装载本地文本后重取基线时，把 _mode 钉回渲染时的设备模式
   * （否则「用户先切本地文本、文本后装载完成」会把模式变更一并吞进基线=保存钮恒灰）。 */
  function cfgDirtyKey() { return "cfgdirty_" + g_cfg.sub; }
  function cfgSnapTake(modeOverride) {
    var v = {};
    ["cfgOta", "cfgPod", "cfgCity", "wdUrl", "wdUser", "wdPwd", "wdDir", "txtUrl", "txtArea"].forEach(function (id) {
      var e = document.getElementById(id);
      if (e) v[id] = e.value;
    });
    /* _mode 仅当子项还有单选时入快照（三概念改版后内容源已无单选，恒缺省；
     * 保留机制兼容其它带 radio 的子项） */
    var sel = document.querySelector("#cfgSub input[type=radio]:checked");
    if (sel) v._mode = modeOverride || sel.value;
    return JSON.stringify(v);
  }
  function cfgDirtyRefresh() {
    var btn = document.getElementById("cfgSaveBtn");
    if (!btn) return;
    var clean = cfgSnapTake() === (g_cfg.dirty[cfgDirtyKey()] || "");
    btn.classList.toggle("dis", clean);
    btn.setAttribute("aria-disabled", clean ? "true" : "false");
    if (!clean) cfgMsgSet("", false); /* 重新编辑=清掉上一次保存结果 */
    g_pst.armed = false; /* 编辑即解除节目清单二击确认臂 */
  }
  /* 保存结果常驻行（#cfgMsg）：toast 只活 2.5s，用户经常错过；成功/失败/无改动
   * 都必须留下可读回执（2026-11-15 用户报「保存没有任何反馈」）。 */
  function cfgMsgSet(text, err) {
    g_cfgMsg.text = text || "";
    g_cfgMsg.err = !!err;
    cfgMsgApply();
  }
  function cfgMsgApply() {
    var el = document.getElementById("cfgMsg");
    if (!el) return;
    el.textContent = g_cfgMsg.text;
    el.style.color = g_cfgMsg.err ? "#e07a6a" : "#7ec97e";
  }

  /* ===== 大文本框自适应高度（2026-11-15 用户定案）=====
   * 高度=内容实际高（随编辑伸缩）；上界=视口高 − 框在页内位置 − 底部按钮区 140px
   * （保证保存钮不出屏），下限 160px；超长内容框内滚动。 */
  function fitTextareaEl(ta, minH) {
    if (!ta || ta.style.display === "none") return;
    var top = 0, n = ta;
    while (n) { top += n.offsetTop; n = n.offsetParent; }
    var maxH = Math.max(minH, Math.round(window.innerHeight - top - 140));
    ta.style.height = "auto";
    var h = Math.max(minH, Math.min(maxH, ta.scrollHeight));
    ta.style.height = h + "px";
  }
  function fitTextareas() {
    fitTextareaEl(document.getElementById("txtArea"), 160);
    fitTextareaEl(document.getElementById("fmNamesArea"), 160);
    fitTextareaEl(document.getElementById("pstArea"), 160);
  }
  window.addEventListener("resize", fitTextareas);
  function cfgDirtyMark() { g_cfg.dirty[cfgDirtyKey()] = cfgSnapTake(); }

  /* 配置缓存（秒开用）：按设备 IP 分键（多设备切换不串味） */
  function cfgCacheGet() {
    try {
      var c = JSON.parse(localStorage["rc_cfg_" + g_ip] || "null");
      if (c && typeof c.radiourl === "string") return c;
    } catch (e) {}
    return null;
  }
  function cfgCacheSet(j) {
    try { localStorage["rc_cfg_" + g_ip] = JSON.stringify(j); } catch (e) {}
  }

  function cfgRenderSub() {
    var el = $("cfgSub");
    var m = cfgSubMeta(g_cfg.sub);
    if (!m) { el.innerHTML = '<div class="sec">未知子项</div>'; return; }
    var gen = ++g_cfgRenderGen;
    $("rHead").textContent = "配置 · " + m.group.name + " · " + m.sub.name;
    /* 内容源子项：先取 cfg（模式位+URL 真值）再渲——「数据先取、后渲染」，
     * 彻底消灭「渲染用旧记忆/默认值→回显错位」的时序问题（v2.1 编码期定案） */
    if (g_cfg.sub === "netradio" || g_cfg.sub === "podcast") {
      /* 跨子项切换=文本缓存作废（保持「每次进子项读设备」的新鲜度，防陈旧文本误存）；
       * 同子项的二次渲染（缓存秒开→cfg 真值）才复用文本——专治切换闪烁。 */
      if (g_txt.lastSub !== g_cfg.sub) { g_txt.loaded = false; g_txt.lastSub = g_cfg.sub; }
      var kind = g_cfg.sub === "netradio" ? 0 : 1; /* 0=net 1=pod（设备端数字口径） */
      var kindTxt = g_cfg.sub === "netradio" ? "net" : "pod";
      /* 缓存先出：设备写 flash/导入目录期间 cfg 可能 1~10s 不回，先用上次值把
       * 表单秒开（标「读取中」小字），真值回来再覆盖。 */
      var cached = cfgCacheGet();
      if (cached) {
        if (kind === 0) window.__rcRadioMode = cached.radioMode || 0;
        else window.__rcPodMode = cached.podMode || 0;
        cfgRenderSubDone(el, kind, kindTxt, cached);
      } else {
        el.innerHTML = '<div class="sec">读取中…</div>';
      }
      api("cfg").then(function (j) {
        if (gen !== g_cfgRenderGen) return; /* 已切走：丢弃过期渲染 */
        if (!j) {
          if (!cached) el.innerHTML = '<div class="sec">读取失败（设备忙，稍后重试）</div>';
          return;
        }
        cfgCacheSet(j);
        var m1 = kind === 0 ? (j.radioMode || 0) : (j.podMode || 0);
        var u1 = kind === 0 ? (j.radiourl || "") : (j.podUrl || "");
        var m0 = kind === 0 ? ((cached && cached.radioMode) || 0) : ((cached && cached.podMode) || 0);
        var u0 = kind === 0 ? ((cached && cached.radiourl) || "") : ((cached && cached.podUrl) || "");
        /* 播客：能力位（podPrepared 字段存在性=新固件）与 podGen（mode 2 导入完成）
         * 也参与「同值跳过」判——旧缓存缺字段/旧 podGen 时必须重渲出解析面板/新状态 */
        var p1 = kind === 1 ? (typeof j.podPrepared !== "undefined") : false;
        var p0 = kind === 1 ? !!(cached && typeof cached.podPrepared !== "undefined") : false;
        var g1 = kind === 1 ? (j.podGen || 0) : 0;
        var g0 = kind === 1 ? ((cached && cached.podGen) || 0) : 0;
        if (kind === 0) window.__rcRadioMode = m1;
        else window.__rcPodMode = m1;
        if (cached && m0 === m1 && u0 === u1 && p0 === p1 && g0 === g1) {
          /* 缓存渲染已与设备一致：不重渲——重渲会清空 textarea 并触发第二次 export
           * 拉取（用户 2026-11-18 报障「切过去一闪一部分」的根因）。 */
          cfgRenderNav();
          return;
        }
        cfgRenderSubDone(el, kind, kindTxt, j);
        cfgRenderNav(); /* 配置屏左列焦点跟随（用户报障 2026-11-15：cfgNav 只在
                         * showScreen 渲一次，子项切换不重渲=on 停在旧项；
                         * 注意 renderLeft() 在配置屏渲的是主页 leftScroll 无效） */
      });
      return;
    }
    var h = ''; /* 设备信息已上顶栏小字体（用户定案 2026-11-15），子项内容不再重复 */
    if (g_cfg.sub === "netradio" || g_cfg.sub === "podcast") {
      /* 数据先取后渲（见上）：此分支不再走静态 h——由 cfgRenderSubDone 处理 */
      return;
    } else if (g_cfg.sub === "webdav") {
      /* 凭据独立节（用户定案 2026-11-15，对齐门户「订阅播放」段：密码单独设，
       * 不与地址/目录混存一张表单——密码框留空=不改，独立「设置凭据」钮提交） */
      h += '<div class="sec">服务器地址（只到主机，目录含首尾 /）</div>' +
        '<input type="text" id="wdUrl" style="width:100%" placeholder="http://nas:5002/">' +
        '<div class="sec" style="margin-top:8px">初始目录</div>' +
        '<input type="text" id="wdDir" style="width:100%" placeholder="/音乐/">' +
        '<div class="sec" style="margin-top:14px">账号 / 密码（密码单独设置；留空=不改）</div>' +
        '<div style="display:flex;gap:6px;align-items:flex-end">' +
        '<div style="flex:1 1 0;min-width:0"><div class="sec" style="margin:0 0 4px">账号</div>' +
        '<input type="text" id="wdUser" style="width:100%;min-width:0;box-sizing:border-box" placeholder="user"></div>' +
        '<div style="flex:1 1 0;min-width:0"><div class="sec" style="margin:0 0 4px">密码</div>' +
        '<input type="password" id="wdPwd" style="width:100%;min-width:0;box-sizing:border-box" placeholder="' +
        (g_wdPwdSet ? "已设置（留空=不改）" : "pwd") + '"></div>' +
        '</div>' +
        /* 全部动作同一行（2026-11-15 用户定案）：保存(连接节)/设置凭据/测试连接/清除凭据 */
        '<div class="frow"><button class="pri" id="cfgSaveBtn">保存</button>' +
        '<button id="wdCredSave">设置凭据</button>' +
        '<button id="wdTest">测试连接</button>' +
        '<button id="wdClr" style="color:#e07a6a;border-color:#5a3a34">清除凭据</button>' +
        '<span class="sec" id="wdCredMsg" style="letter-spacing:0;margin:0"></span></div>';
    } else if (g_cfg.sub === "preset") {
      /* 纯文本批量编辑（2026-11-15 用户定案，全量替换语义）：#波段标签（可选）+
       * 频率[,台名]；页面归段/预检，设备只接收存储。保存=kind=3 分块上传。 */
      h += '<div class="sec" style="letter-spacing:0;color:#e07a6a">保存将以文本为准全量替换全部波段——未列出的波段将被清空</div>' +
        '<div class="sec" id="pstBanner" style="letter-spacing:0;color:#d8a94e"></div>' +
        '<div class="sec" style="letter-spacing:0;color:#8d857a">每行：#波段标签（可选）/ 频率,台名（台名可省；5000=5000kHz；5MHz 单位忽略大小写；写错段自动归位）</div>' +
        '<textarea id="pstArea" style="width:100%;height:160px;overflow-y:auto;font-family:monospace;font-size:12px" placeholder="#VHF 调频&#10;98.0,河北交通台&#10;5000,授时台"></textarea>' +
        '<div class="frow"><button class="pri" id="pstSave">保存</button>' +
        '<button id="pstRetry" style="display:none">重试</button>' +
        '<span class="sec" id="pstMsg" style="letter-spacing:0;margin:0"></span></div>';
    } else if (g_cfg.sub === "fmname") {
      /* 纯文本批量编辑（2026-11-15 用户定案）：不要逐行表格，直接写
       * `频率,台名` 每行一条；保存=整表替换（设备端 rcFmNamesParse）。 */
      h += '<div class="sec" style="letter-spacing:0">频率→名称（显示优先级：预置台名&gt;RDS&gt;此表&gt;内置网格表）</div>' +
        '<div class="sec" id="fmNamesBanner" style="letter-spacing:0;color:#d8a94e"></div>' +
        '<div class="sec" style="letter-spacing:0;color:#8d857a">每行一条：频率,台名（例 91.1 MHz,北京文艺 或 5000,授时台；省略单位=kHz；空行/#注释忽略）</div>' +
        '<textarea id="fmNamesArea" style="width:100%;height:160px;overflow-y:auto;font-family:monospace;font-size:12px" placeholder="91.1 MHz,北京人民广播电台文艺广播"></textarea>' +
        '<div class="frow"><button class="pri" id="fmNamesSave">保存</button>' +
        '<button id="fmNamesRetry" style="display:none">重试</button>' +
        '<button id="fmNamesReset">恢复内置表</button>' +
        '<span class="sec" id="fmNamesMsg" style="letter-spacing:0;margin:0"></span></div>' +
        '<div class="sec" style="margin-top:14px;color:#8d857a">频率别名（收音机页 ✎ 写入）与上表独立；清空只删自定义频率名，不动预置台/上表。</div>' +
        '<div class="frow"><button id="fmAliasClear" style="color:#e07a6a;border-color:#5a3a34">清空全部频率别名</button>' +
        '<span class="sec" id="fmAliasMsg" style="letter-spacing:0;margin:0"></span></div>';
    } else if (g_cfg.sub === "ota") {
      h += '<div class="sec">OTA 固件服务器地址（http(s):// 开头）</div>' +
        '<input type="text" id="cfgOta" style="width:100%" placeholder="http://…">' +
        '<div class="frow"><button class="pri" id="cfgSaveBtn">保存</button>' +
        '<span class="sec" id="cfgMsg" style="letter-spacing:0;margin:0"></span></div>';
    } else if (g_cfg.sub === "backup") {
      /* 备份与重启（2026-11-15 §13）：重启两击确认；导入/导出占位（.dis 灰态可点
       * toast「即将上线」——E7 教训：真 disabled 吞点击=零反馈）。 */
      h += '<div class="sec" style="letter-spacing:0;color:#e07a6a">重启将中断当前播放，设备约 15~20 秒后恢复</div>' +
        '<div class="frow rbrow"><button id="rbReboot" style="color:#e07a6a;border-color:#5a3a34">重启</button>' +
        '<button class="dis" id="rbExport">导出配置</button>' +
        '<button class="dis" id="rbImport">导入配置</button>' +
        '<span class="sec" id="rbMsg" style="letter-spacing:0;margin:0"></span></div>';
    } else if (g_cfg.sub === "wifi") {
      /* WiFi 配置（§13）：凭据仓列表（密码只显掩码）+ 手动添加；不发起连接
       * （会断自己的 RC 会话）；添加置顶会改变设备下次连接优先序（提示透明化）。 */
      h += '<div class="sec" id="wfBanner" style="letter-spacing:0;color:#d8a94e"></div>' +
        '<div id="wfList"><span class="sec">载入中…</span></div>' +
        '<div class="sec" style="margin-top:10px">添加网络（密码留空=开放网络；最多保存 5 条）</div>' +
        '<div class="frow"><input type="text" id="wfSsid" placeholder="SSID" style="flex:1;min-width:120px">' +
        '<input type="password" id="wfPass" placeholder="密码（开放网络留空）" style="flex:1;min-width:120px">' +
        '<button class="pri" id="wfAdd">添加</button></div>' +
        '<div class="frow"><span class="sec" id="wfMsg" style="letter-spacing:0;margin:0"></span></div>';
    } else if (g_cfg.sub === "city") {
      /* 城市码：真实名称 + 按名搜索反查（对齐门户）；手改码保留为高级入口 */
      h += '<div class="sec" id="wxName" style="letter-spacing:0;color:#d8a94e">当前城市：—</div>' +
        '<div class="sec" style="margin-top:10px">按名称搜索（如 廊坊、河北 廊坊）</div>' +
        '<input type="text" id="wxQ" style="width:100%" placeholder="输入中文城市名">' +
        '<div id="wxList"></div>' +
        '<div class="sec" style="margin-top:10px">城市码（可手动修改；清空=恢复默认城市）</div>' +
        '<input type="text" id="cfgCity" style="width:100%" placeholder="如 101090601">' +
        '<div class="frow"><button class="pri" id="cfgSaveBtn">保存</button>' +
        '<button id="wxClear" style="color:#e07a6a;border-color:#5a3a34">恢复默认城市</button>' +
        '<span class="sec" id="cfgMsg" style="letter-spacing:0;margin:0"></span></div>';
    }
    el.innerHTML = h;
    cfgBindSub();
    cfgDirtyMark();
    cfgDirtyRefresh();
    /* 数据加载（非内容源子项；内容源在 cfgRenderSubDone 自拉） */
    if (g_cfg.sub === "webdav") { loadWdav(); }
    else if (g_cfg.sub === "preset") { loadPstEditor(); }
    else if (g_cfg.sub === "fmname") { loadFmNames(); }
    else if (g_cfg.sub === "ota" || g_cfg.sub === "city") { loadCfg(); }
    else if (g_cfg.sub === "wifi") { loadWifiList(); }
    cfgMsgApply(); /* 重建 #cfgMsg 后回填保存回执（成功后的自动重渲不吞提示） */
    fitTextareas(); /* 自适应高度：模板刚渲染（空框=min 高） */
    pollOnce();
  }
  function kindOfSub() { return g_cfg.sub === "netradio" ? "net" : "pod"; }

  /* ===== 配置页·节目清单纯文本批量编辑（2026-11-15 用户定案，全量替换语义）=====
   * 文本=预置表全集：`#波段标签`（可选，仅分组）+ `频率[,台名]`（台名可省）。
   * 页面归段/预检（波段表 lo/hi 升序首中，与设备 rcPresetsAssignBand 同规则），
   * 保存=kind=3 分块上传 → 设备按文本全量替换所有波段（未列出的清空）。
   * 频率解析规则与频率名称一致（大小写不敏感单位/无单位=kHz/全角逗号/同频后者覆盖）。 */
  function pstBandOf(khz) {
    if (!g_bands || !g_bands.bands) return -2; /* 波段表未就绪 */
    for (var i = 0; i < g_bands.bands.length; i++) {
      var b = g_bands.bands[i];
      if (b.id >= RC_CFG_BAND_MAX) continue; /* ALL=扫描伪波段，不归段 */
      if (khz >= b.lo && khz <= b.hi) return b.id;
    }
    return -1;
  }
  function pstBandLabel(bandId) {
    if (!g_bands || !g_bands.bands) return String(bandId);
    for (var i = 0; i < g_bands.bands.length; i++)
      if (g_bands.bands[i].id === bandId)
        return g_bands.bands[i].name + (g_bands.bands[i].cn ? " " + g_bands.bands[i].cn : "");
    return String(bandId);
  }
  function setPstMsg(text, err) {
    var el = document.getElementById("pstMsg");
    if (!el) return;
    el.textContent = text || "";
    el.style.color = err ? "#e07a6a" : "#7ec97e";
  }
  function pstSetState(st, msgText, err) {
    g_pst.st = st;
    var ta = document.getElementById("pstArea");
    if (ta) ta.disabled = (st !== "ready");
    var sv = document.getElementById("pstSave");
    if (sv) sv.disabled = (st !== "ready");
    var rt = document.getElementById("pstRetry");
    if (rt) rt.style.display = (st === "failed") ? "" : "none";
    setPstMsg(msgText, err);
  }
  function pstFreqText(khz) {
    /* 预置编辑器频率文本：AM 保留 kHz 原值；VHF 按精确 kHz 输出（最多 3 位小数），
     * 不再 toFixed(1)——否则 90550 会被写成 90.5 MHz=90500，保存即丢 50k 精度。 */
    if (khz < 30000) return String(khz);
    return (khz / 1000).toFixed(3).replace(/0+$/, "").replace(/\.$/, "") + " MHz";
  }
  function pstSerialize(collected) {
    var out = [];
    collected.forEach(function (c) {
      /* VHF（id 0）始终列标题——即使本段 0 台，用户也能看到并直接在下面补台；
       * 其它空段保持省略，避免编辑区被 20 个空标题淹没。 */
      if (!c.presets.length && c.id !== 0) return;
      out.push("#" + c.name + (c.cn ? " " + c.cn : ""));
      c.presets.forEach(function (p) {
        var fq = pstFreqText(p.khz);
        /* band 接口的 stn=纯槽位名（编辑器唯一的 round-trip 名源）；name 是旧字段，
         * 2.26.48 后 band 响应已不输出——读 p.name 会把所有预置名静默写成空。 */
        out.push(fq + (p.stn ? "," + p.stn : ""));
      });
      out.push("");
    });
    return out.join("\n");
  }
  function loadPstEditor() {
    pstSetState("loading", "载入中…", false);
    var ta = document.getElementById("pstArea");
    if (ta) ta.value = "";
    var keep = null;
    try { keep = JSON.parse(localStorage["rc_pst_" + g_ip] || "null"); } catch (e) {}
    if (keep && typeof keep.text === "string") {
      if (ta) ta.value = keep.text;
      g_pst.text = keep.text;
      var bn = document.getElementById("pstBanner");
      if (bn) bn.textContent = "缓存载入，正在刷新…";
    }
    var tries = 0;
    var failName = null; /* 任一波段预置读取失败：整表不可信，禁止保存防误清空 */
    g_listLoading++;
    (function tryBands() {
      loadBands().then(function (ok) {
        if (!ok) {
          if (++tries < 3) { setTimeout(tryBands, 1200); return; }
          g_listLoading--;
          pstSetState("failed", "波段表读取失败（已自动重试 3 次）", true);
          var rt = document.getElementById("pstRetry");
          if (rt) rt.style.display = "";
          return;
        }
        var bands = (g_bands.bands || []).filter(function (b) { return b.id < RC_CFG_BAND_MAX; });
        var collected = bands.map(function (b) {
          return { id: b.id, name: b.name, cn: b.cn, presets: [] };
        });
        var i = 0;
        g_listLoading++;
        (function step() {
          if (i >= collected.length) {
            if (failName) {
              g_listLoading--;
              pstSetState("failed", "预置读取失败（" + failName + "）——已禁止保存，防误清空", true);
              var rt2 = document.getElementById("pstRetry");
              if (rt2) rt2.style.display = "";
              return;
            }
            var text = pstSerialize(collected);
            var ta = document.getElementById("pstArea");
            if (ta && ta.value === g_pst.text) ta.value = text; /* 未被用户编辑才覆盖 */
            g_pst.text = ta ? ta.value : text;
            try { localStorage["rc_pst_" + g_ip] = JSON.stringify({ t: Date.now(), text: text }); } catch (e) {}
            var bn = document.getElementById("pstBanner");
            if (bn) {
              var n = text.split("\n").filter(function (l) { return l && l.charAt(0) !== "#"; }).length;
              bn.textContent = "当前全部预置（" + n + " 台）。保存=全量替换（未列出的波段清空）。";
            }
            g_listLoading--;
            pstSetState("ready", "", false);
            fitTextareaEl(ta, 160);
            pollNow();
            return;
          }
          var c = collected[i];
          var tries2 = 0;
          (function loadPage(off) {
            api("fm/presets?band=" + c.id + "&off=" + off).then(function (j) {
              if (!j) {
                if (++tries2 < 3) { setTimeout(function () { loadPage(off); }, 1200); return; }
                /* 旧实现：失败也 i++ 当空段——随后“全量替换保存”会把该波段预置清空
                 * （2026-11-20 用户报 VHF 消失的疑似路径）。现在整表失败、禁保存。 */
                failName = c.name;
                i = collected.length;
                setTimeout(step, 0);
                return;
              }
              c.presets = c.presets.concat(j.presets || []);
              if (!j.eof && (j.presets || []).length) loadPage(c.presets.length);
              else { i++; setTimeout(step, 80); }
            });
          })(0);
        })();
      });
    })();
  }
  /* 页面预检（与设备 rcPresetsParse/rcPresetsAssignBand 同规则）：错误禁保存 */
  function pstValidate(text) {
    var res = { n: 0, errors: [], autoMoves: [], bandSet: {} };
    var curLabel = "";
    var lines = text.split("\n");
    for (var i = 0; i < lines.length; i++) {
      var raw = lines[i].replace(/\r/g, "").trim();
      if (!raw || raw.charAt(0) === "#") { if (raw) curLabel = raw.slice(1).trim(); continue; }
      var ci = raw.indexOf(",");
      var cj = raw.indexOf("\uFF0C");
      var cut = -1;
      if (ci >= 0 && (cj < 0 || ci < cj)) cut = ci;
      else if (cj >= 0) cut = cj;
      var fpart = (cut >= 0 ? raw.slice(0, cut) : raw).trim();
      var name = cut >= 0 ? raw.slice(cut + 1).trim() : "";
      var m = /^(\d+)(?:\.(\d{1,3}))?\s*(mhz|khz)?$/i.exec(fpart);
      if (!m) { res.errors.push({ line: i + 1, msg: "频率无效" }); continue; }
      var ip = parseInt(m[1], 10), fd = m[2] ? m[2].length : 0;
      var frac = m[2] ? parseInt(m[2], 10) : 0;
      var mul = fd === 0 ? 1000 : fd === 1 ? 100 : fd === 2 ? 10 : 1;
      var unit = (m[3] || "").toLowerCase();
      var khz = unit === "mhz" ? ip * 1000 + frac * mul : ip + (frac * mul >= 500 ? 1 : 0);
      if (!khz || khz > 200000) { res.errors.push({ line: i + 1, msg: "频率超出范围" }); continue; }
      var band = pstBandOf(khz);
      if (band < 0) {
        var hint = (khz < 30000 && fpart.indexOf(".") >= 0 && !unit) ? "（小数频率需带单位，如 " + fpart + " MHz）" : "";
        res.errors.push({ line: i + 1, msg: khz + " kHz 不在任何波段" + hint });
        continue;
      }
      if (name) {
        var enc = new TextEncoder().encode(name).length;
        if (enc > 48) { res.errors.push({ line: i + 1, msg: "台名超 48 字节" }); continue; }
      }
      if (curLabel && g_bands && g_bands.bands) {
        for (var k = 0; k < g_bands.bands.length; k++) {
          var bd = g_bands.bands[k];
          if (bd.id >= RC_CFG_BAND_MAX) continue;
          if (curLabel === bd.name || curLabel === bd.cn) {
            if (bd.id !== band)
              res.autoMoves.push({ line: i + 1, from: curLabel, to: pstBandLabel(band) });
            break;
          }
        }
      }
      res.n++;
      res.bandSet[band] = (res.bandSet[band] || 0) + 1;
    }
    return res;
  }
  function pstSave() {
    if (g_pst.st !== "ready") { setPstMsg("载入未完成", true); return; }
    var ta = document.getElementById("pstArea");
    if (!ta) return;
    var text = ta.value;
    if (text === g_pst.text) { setPstMsg("没有需要保存的修改", false); return; }
    var v = pstValidate(text);
    if (v.errors.length) {
      setPstMsg("第 " + v.errors[0].line + " 行：" + v.errors[0].msg, true);
      toast("保存被拦：第 " + v.errors[0].line + " 行 " + v.errors[0].msg);
      return;
    }
    /* 全量替换警示：设备端有台但文本未列出的波段将被清空 */
    var toClear = [];
    if (g_pst.devCounts) {
      Object.keys(g_pst.devCounts).forEach(function (id) {
        if (g_pst.devCounts[id] > 0 && !v.bandSet[id]) toClear.push(pstBandLabel(+id));
      });
    }
    /* 破坏性操作两击确认（不用 confirm()：IAB/Webview 对话框不可靠，2026-11-15
     * 实测被自动吞掉；页内两击是标准破坏性交互）。清空波段才需要二击。 */
    if (toClear.length && !g_pst.armed) {
      g_pst.armed = true;
      setPstMsg("再点一次「保存」确认——将清空：" + toClear.join("、"), true);
      toast("再点一次「保存」确认全量替换");
      return;
    }
    g_pst.armed = false;
    setPstMsg("保存中…", false);
    g_txtUploading = true;
    cfgTxtSave(3, text, function (d, t) {
      setPstMsg("上传中 " + d + "/" + t + " 块…", false);
    }, 30000).then(function (j) {
      g_txtUploading = false;
      if (!j) { setPstMsg("保存失败（详见 toast）", true); return; }
      g_pst.text = text;
      try { localStorage["rc_pst_" + g_ip] = JSON.stringify({ t: Date.now(), text: text }); } catch (e) {}
      toast("预置表已保存（" + j.n + " 台）");
      setPstMsg("已保存（" + j.n + " 台 / " + Object.keys(v.bandSet).length + " 波段）", false);
    }, function (e) {
      g_txtUploading = false;
      toast("保存失败：" + e);
      setPstMsg("保存失败：" + e, true);
    });
  }
  function pstRetry() { loadPstEditor(); }

  /* ===== 备份与重启（2026-11-15 §13）===== */
  var g_rbArmed = false;
  function setRbMsg(text, err) {
    var el = document.getElementById("rbMsg");
    if (!el) return;
    el.textContent = text || "";
    el.style.color = err ? "#e07a6a" : "#7ec97e";
  }
  function rbRebootClick() {
    if (!g_rbArmed) {
      g_rbArmed = true;
      setRbMsg("再点一次「重启」确认——将中断播放", true);
      toast("再点一次确认重启");
      return;
    }
    g_rbArmed = false;
    setRbMsg("正在重启…设备约 15~20 秒后恢复，页面将自动重连", false);
    api("reboot", "{}", { timeoutMs: 8000 }).then(function (j) {
      /* 设备 800ms 后复位：此响应可能收不到（连接被断）——都按已受理呈现 */
      if (j) toast("重启指令已下发");
    });
  }
  /* ===== WiFi 配置（§13；密码永不回显，仅掩码）===== */
  var g_wf = { cur: -1, armed: -1 };
  function setWfMsg(text, err) {
    var el = document.getElementById("wfMsg");
    if (!el) return;
    el.textContent = text || "";
    el.style.color = err ? "#e07a6a" : "#7ec97e";
  }
  function loadWifiList() {
    var el = document.getElementById("wfList");
    if (el) el.innerHTML = '<span class="sec">载入中…</span>';
    api("wifi").then(function (j) {
      if (!j) { if (el) el.innerHTML = '<span class="sec" style="color:#e07a6a">读取失败（设备忙，重进重试）</span>'; return; }
      g_wf.cur = j.cur;
      var list = j.list || [];
      var bn = document.getElementById("wfBanner");
      if (bn) bn.textContent = "已保存 " + list.length + "/5 条网络" + (g_wf.cur >= 0 ? "，当前连接：" + (list[g_wf.cur] ? list[g_wf.cur].s : "") : "");
      el.innerHTML = list.map(function (w) {
        var cur = (g_wf.cur === w.i);
        return '<div class="strow' + (cur ? " play" : "") + '"><span class="nm">' + escH(w.s) +
          ' <span class="cnt">' + (w.hasP ? "已存密码" : "开放网络") + (cur ? " · 当前连接" : "") + '</span></span>' +
          '<span class="go">' + (w.i > 0 ? '<button class="ncbtn" data-wi="' + w.i + '" data-wa="top">置顶</button>' : "") +
          '<button class="ncbtn" data-wi="' + w.i + '" data-wa="del" style="color:#e07a6a">删</button></span></div>';
      }).join("") || '<span class="sec">尚无保存的网络</span>';
      Array.prototype.forEach.call(el.querySelectorAll(".ncbtn"), function (b) {
        b.onclick = function () {
          var i = +b.getAttribute("data-wi"), a = b.getAttribute("data-wa");
          if (a === "del") {
            if (g_wf.armed !== i) {
              g_wf.armed = i;
              setWfMsg("再点一次「删」确认删除该网络", true);
              return;
            }
            g_wf.armed = -1;
            api("wifi", JSON.stringify({ act: "del", i: i })).then(function (j2) {
              if (j2) { toast("已删除"); setWfMsg("已删除", false); }
              loadWifiList();
            });
          } else {
            api("wifi", JSON.stringify({ act: "top", i: i })).then(function (j2) {
              if (j2) { toast("已设为优先"); setWfMsg("已设为优先（设备下次连接优先尝试）", false); }
              loadWifiList();
            });
          }
        };
      });
    });
  }
  function wfAddClick() {
    var s = document.getElementById("wfSsid");
    var p = document.getElementById("wfPass");
    if (!s || !s.value.trim()) { setWfMsg("SSID 不能为空", true); return; }
    var body = { s: s.value.trim(), p: p ? p.value : "" };
    api("wifi", JSON.stringify(body)).then(function (j) {
      if (!j) { setWfMsg("添加失败（校验不过或设备忙）", true); return; }
      if (j.evicted) toast("仓已满，已淘汰：" + j.evicted);
      else toast("已添加并设为优先");
      setWfMsg("已添加（设备下次连接将优先尝试此网络）" + (j.evicted ? "；已淘汰：" + j.evicted : ""), false);
      if (s) s.value = "";
      if (p) p.value = "";
      loadWifiList();
    });
  }

  /* ===== 配置页·天气城市搜索（§3.4；对齐门户 300ms 防抖/纯 ASCII 不搜）===== */
  function wxCitySearch(q) {
    var box = $("wxList");
    if (!box) return;
    var hasNonAscii = false;
    for (var i = 0; i < q.length; i++)
      if (q.charCodeAt(i) >= 0x80) { hasNonAscii = true; break; }
    if (!q || !hasNonAscii) { box.innerHTML = ""; return; }
    api("city/search", JSON.stringify({ q: q })).then(function (j) {
      if (!j) { box.innerHTML = '<div class="sec" style="color:#e07a6a">搜索暂不可用（设备忙）</div>'; return; }
      var list = j.list || [];
      if (!list.length) { box.innerHTML = '<div class="sec">未找到匹配地区（仅支持中文名）</div>'; return; }
      box.innerHTML = list.map(function (it, i) {
        return '<div class="strow" data-wxi="' + i + '"><span class="nm1">' + escH(it.label) +
          '</span><span class="go">' + it.code + '</span></div>';
      }).join("");
      Array.prototype.forEach.call(box.querySelectorAll(".strow[data-wxi]"), function (row) {
        row.onclick = function () {
          var it = list[+row.getAttribute("data-wxi")];
          var c = $("cfgCity");
          if (c) { c.value = String(it.code); c.dispatchEvent(new Event("input")); }
          var wn = $("wxName");
          if (wn) wn.textContent = "已选择：" + it.label + "（" + it.code + "），点保存生效";
          box.innerHTML = "";
          cfgDirtyRefresh();
        };
      });
    });
  }

  /* 内容源子项渲染（数据先取后渲——cfgRenderSub 取回 cfg 后调用本函数） */
  function cfgRenderSubDone(el, kind, kindTxt, j) {
    var urlVal = kind === 0 ? (j.radiourl || "") : (j.podUrl || "");
    /* 三概念改版（2026-12-01 用户定案，网收/播客同构）：①订阅地址（可不填，仅同步
     * 来源）②本地文本（工作副本，同步/手编/保存）③解析并下发（仅播客）。
     * 模式概念（url/local 单选、下发后专用视图）整体隐藏——弹窗已是下发终态，
     * 页面恒渲染同一模板（2026-12-01 用户复核：下发后专用界面完全没必要）。 */
    var canParse = kind === 1 && typeof j.podPrepared !== "undefined" && !!podParseBase();
    var h = ''; /* 设备信息已上顶栏小字体（用户定案 2026-11-15） */
    h += '<div class="sec">① 订阅地址<span style="letter-spacing:0;color:#8d857a">（可不填）</span></div>';
    h += '<input type="text" id="txtUrl" style="width:100%" placeholder="http://…">';
    h += '<div class="frow"><button id="txtSnap">↻ 同步到本地文本</button>' +
      '<span class="sec" id="cfgMsg" style="letter-spacing:0;margin:0"></span></div>';
    h += '<div class="sec" style="margin-top:12px">② 本地文本<span style="letter-spacing:0;color:#8d857a">（' +
      (kind === 0 ? "台目清单：#分类 / 名称,URL" : "URL 清单，每行一个") + '）</span></div>';
    h += '<textarea id="txtArea" style="width:100%;height:160px;overflow-y:auto;font-family:monospace;font-size:12px" placeholder="' +
      (kind === 0 ? "每行：名称,URL（# 行为分类）" : "每行一个 URL（喜马专辑 / RSS 地址）") + '"></textarea>';
    h += '<div class="frow"><button class="pri" id="cfgSaveBtn">保存</button>' +
      '<button id="txtRetry" style="display:none">重试</button></div>';
    if (canParse) {
      /* ③ 行右侧小字=设备当前播客状态（唯一状态锚；弹窗已给下发终态，此处不再设按钮组） */
      var stTxt = "";
      if ((j.podFeeds || 0) > 0) stTxt = "设备：" + j.podFeeds + "主题" + j.podEps + "集";
      else if (j.podMsg) stTxt = "设备：" + j.podMsg;
      h += '<div class="sec" style="margin-top:12px">③ 解析并下发' +
        (stTxt ? '<span style="letter-spacing:0;color:' + (j.podLastOk ? "#8d857a" : "#e07a6a") + '">　' +
          escH(stTxt) + '</span>' : '') + '</div>';
      h += '<div class="frow"><button class="pri" id="podParseBtn">🔍 解析并下发</button>' +
        '<span class="sec" id="podParseMsg" style="letter-spacing:0;margin:0"></span></div>';
    }
    el.innerHTML = h;
    var tu = document.getElementById("txtUrl");
    if (tu) tu.value = urlVal;
    window.__rcSrcBase = { url: urlVal }; /* ①的设备真值基线（保存/同步的差异比对锚） */
    /* 同子项重渲（cfg 真值回填/保存后自动重渲）：文本缓存直接复用——不重复 export
     * 拉取；换子项（net↔pod）才作废重拉。textarea 恒显 → 两个模式都装载。 */
    var reuseTxt = g_txt.loaded && g_txt.textKind === kindTxt;
    if (!reuseTxt) g_txt.loaded = false;
    cfgBindSub();
    cfgDirtyMark();
    cfgDirtyRefresh();
    cfgMsgApply(); /* 保存后的自动重渲回填回执 */
    fitTextareas(); /* 模板渲染后自适应高度（空框=min） */
    var rtb = document.getElementById("txtRetry");
    if (rtb) rtb.onclick = function () { cfgLoadLocalText(); }; /* 读取失败重试 */
    if (reuseTxt) {
      var ta0 = document.getElementById("txtArea");
      if (ta0) { ta0.value = g_txt.text; fitTextareaEl(ta0, 160); }
      g_cfg.dirty[cfgDirtyKey()] = cfgSnapTake();
      cfgDirtyRefresh();
    } else {
      cfgLoadLocalText();
    }
  }

  /* ================= 右列渲染 ================= */
  /* /api/rc/cfg GET 回显（IA 重构：ota/city 子项用；radiourl 键由 cfgLoadSrc 消费） */
  function loadCfg() {
    /* 缓存先回显（秒开），真值回来再覆盖并更新基线 */
    var applyCfg = function (j) {
      var o = document.getElementById("cfgOta");
      if (o) o.value = j.otaUrl || "";
      var c = document.getElementById("cfgCity");
      if (c) c.value = j.city || "";
      g_city.name = j.cityName || "";
      var wn = document.getElementById("wxName");
      if (wn) {
        wn.textContent = j.city
          ? "当前城市：" + (j.cityName || "码表未收录") + "（" + j.city + "）"
          : "当前城市：未配置（默认城市）";
      }
      cfgDirtyMark(); /* 回填后的值=干净基线（否则保存钮初次即亮） */
      cfgDirtyRefresh();
    };
    var cached = cfgCacheGet();
    if (cached) applyCfg(cached);
    api("cfg").then(function (j) {
      if (!j) return;
      cfgCacheSet(j);
      applyCfg(j);
    });
  }
  function rHeadText() {
    if (g_tab === "net") return g_sel.net ? g_sel.net.name : "选择左侧分类";
    if (g_tab === "fm") {
      var cur = g_lastStatus && g_lastStatus.fm ? g_lastStatus.fm.band : "";
      return cur ? "频段 " + cur + " 预置台" : "预置台（当前频段）";
    }
    return "—"; /* pod/WebDav Tab 由 renderWdRight 自管表头 */
  }
  /* WebDav Tab 右列：文件列表=播放队列（高亮随 status wd.cur 秒级跟随设备自动续播） */
  function renderWdRight() {
    var el = $("rightRows");
    var w = g_lastStatus && g_lastStatus.wd ? g_lastStatus.wd : null;
    var sameDir = !!(w && ((w.dir || "") === (g_wd.dirName || ""))); /* 目录名比对：浏览到他处不高亮 */
    var curIdx = sameDir && w.cur >= 0 ? w.cur : -1;
    $("moreBtn").style.display = "none";
    if (g_wd.cfg === false) {
      $("rHead").textContent = "📁 WebDAV";
      el.innerHTML = '<div class="sec">未配置服务器——顶栏 ⚙ 设备配置里填写 WebDAV 段</div>';
      return;
    }
    if (g_wd.fail) {
      $("rHead").textContent = "📁 WebDAV";
      el.innerHTML = '<div class="sec" style="color:#e07a6a">加载失败：' + wdFailTxt(g_wd.fail) + "</div>" +
        '<div class="strow" data-wact="reload"><span class="nm">↻ 重试</span><span class="go">重载本目录</span></div>';
      Array.prototype.forEach.call(el.querySelectorAll(".strow"), function (b) {
        b.onclick = function () { wdNav({ act: "reload" }); };
      });
      return;
    }
    var head = "📁 " + (g_wd.dirName || "服务器根") + " · " + g_wd.files.length + " 首";
    if (curIdx >= 0 && w.name) head += " · ▶ " + w.name;
    $("rHead").textContent = head;
    el.innerHTML = g_wd.files.map(function (f) {
      var play = curIdx >= 0 && curIdx === f.i;
      var mb = f.s ? (f.s / 1048576).toFixed(1) + " MB" : "";
      return '<div class="strow' + (play ? " play" : "") + '" data-widx="' + f.i + '">' +
        '<span class="nm">' + escH(f.n) + '</span><span class="go">' +
        (play ? "▶ 播放中" : (mb || "播放")) + "</span></div>";
    }).join("") ||
      '<div class="sec">' + (g_wd.busy ? "" : (g_wd.dirs.length
        ? "本层无音频文件——音频在左侧子目录里"
        : "本目录无可播文件（支持 mp3/wma/flac）")) + "</div>";
    Array.prototype.forEach.call(el.querySelectorAll(".strow[data-widx]"), function (b) {
      b.onclick = function () {
        if (!g_lastStatus || !g_lastStatus.wd) return;
        /* gen 随请求上送：设备执行期严格校验，浏览代数已推进=409 stale（轮询自愈） */
        api("wd/play", JSON.stringify({ idx: +b.getAttribute("data-widx"), gen: g_lastStatus.wd.gen }))
          .then(function (j) { if (j) pollOnce(); });
      };
    });
  }

  function renderRight() {
    if (g_tab !== "fm") $("rightRows").dataset.fmSig = "";
    if (g_tab === "fav") { favRenderRight(); return; }
    if (g_tab === "pod") { renderWdRight(); return; }
    $("rHead").textContent = rHeadText();
    var el = $("rightRows");
    if (g_tab === "net") {
      var cur = g_lastStatus && g_lastStatus.net ? g_lastStatus.net.station : "";
      el.innerHTML = g_stations.map(function (s) {
        var play = cur && cur === s.name;
        return '<div class="strow' + (play ? " play" : "") + '" data-idx="' + s.idx + '"><span class="nm">' +
          escH(s.name) + '</span><span class="go">' + (play ? "▶ 播放中" : "播放") + "</span></div>";
      }).join("") || '<div class="sec">无条目</div>';
      Array.prototype.forEach.call(el.querySelectorAll(".strow"), function (b) {
        b.onclick = function () {
          var sel = g_sel.net;
          if (!sel) return;
          /* 本地立即回显（同 FM 预置台）：hero/列表 ▶ 0ms 切换，真状态由快刷窗确认。
           * 旧版裸等轮询——设备端翻名链（intent 派发+切页+doPlay 停流前奏）数百 ms~秒级，
           * 播放态轮询 2.5s=页面滞后数秒（用户报障）。播客剧集同走本端点，一并受益。 */
          var idx = +b.getAttribute("data-idx");
          for (var k = 0; k < (g_stations || []).length; k++)
            if (g_stations[k].idx === idx) {
              if (g_lastStatus && g_lastStatus.net) {
                g_lastStatus.net.station = g_stations[k].name;
                /* 跨源点台（设备在其他声源）：设备将切网收源，hero 按预期源渲染
                 * （真状态由快刷窗确认；设备拒绝时 2s 内弹回） */
                g_lastStatus.src = "net";
                render(g_lastStatus);
                renderRight(); /* render 不重绘列表：▶ 标记立即翻转 */
              }
              break;
            }
          var body = { v: sel.v, idx: idx };
          body.src = sel.src;
          api("net/station", JSON.stringify(body)).then(pollNow);
        };
      });
      $("moreBtn").style.display = (g_off < g_total) ? "" : "none";
      $("moreBtn").textContent = "加载更多（" + g_off + "/" + g_total + "）";
    } else if (g_tab === "fm") {
      var curK = g_lastStatus && g_lastStatus.fm ? g_lastStatus.fm.khz : 0;
      var fmRows = g_presets && g_presets.length ? g_presets : [];
      /* 列表指纹：轮询/SSE 每拍调用 renderRight 时，数据未变不重建 DOM——
       * 旧实现每秒重写 innerHTML 会把用户滚动位置打回顶部（报障「上下异常跳动」）。
       * 当前播放频率/切段 pending 变化仍会重建，保证 ▶ 标记和切段占位及时。 */
      var listBand = g_fmBandPending >= 0 ? g_fmBandPending
        : (g_lastStatus && g_lastStatus.fm ? g_lastStatus.fm.bandId : -1);
      var fmSig = listBand + "|" + (g_presetsBand || "") + "|" + (curK || 0) + "|" +
        fmRows.map(function (p) {
          return p.index + ":" + p.khz + ":" + (p.disp || p.stn || p.name || "");
        }).join(",");
      if (el.dataset.fmSig === fmSig) return;
      el.dataset.fmSig = fmSig;
      var keepScr = el.scrollTop;
      el.innerHTML = fmRows.map(function (p) {
        var play = curK && curK === p.khz;
        /* 台名主体/频率弱化（用户定案 2026-11-14，与 hero 同语义；频率在台名下方堆叠）：
         * disp=band 模式附带解析名（槽位名不写回）；stn=无参响应解析名；无名=未知电台 */
        var nm = p.disp || p.stn || p.name || "未知电台";
        /* 频率单位跟波段：AM 族显示 kHz 原值，VHF 显示精确 MHz（50k 不四舍五入）。
         * 旧实现一律 toFixed(1)，MW 639 会显示成 0.6 MHz。 */
        var freqTxt = p.khz < 30000 ? p.khz + " kHz" : pstFreqText(p.khz);
        return '<div class="strow' + (play ? " play" : "") + '" data-i="' + p.index + '">' +
          '<div class="nm2"><span class="nm1">' + escH(nm) + '</span>' +
          '<span class="fsub">' + freqTxt + '</span>' +
          '</div><span class="go">' +
          (play ? "▶ 播放中" : "播放") + "</span></div>";
      }).join("") || (g_fmBandPending >= 0
        ? '<div class="sec">正在切换到 ' + fmBandNameOf(g_fmBandPending) + "…</div>"
        : '<div class="sec">当前频段暂无预置台</div>');
      el.scrollTop = keepScr;
      Array.prototype.forEach.call(el.querySelectorAll(".strow"), function (b) {
        b.onclick = function () {
          /* 本地立即回显（真状态由 pollNow 快刷窗确认）——设备切台是即时的，
           * 旧版只等下一轮轮询，播放态轮询慢时页面滞后数秒（用户报障）。 */
          var idx = +b.getAttribute("data-i"), p = null;
          for (var k = 0; k < (g_presets || []).length; k++)
            if (g_presets[k].index === idx) { p = g_presets[k]; break; }
          if (p && g_lastStatus && g_lastStatus.fm)
          {
            /* 跨源点预置台（设备在其他声源）：设备将切 FM 源，hero 按预期源渲染 */
            g_lastStatus.src = "fm";
            g_lastStatus.fm.khz = p.khz;
            g_lastStatus.fm.stnName = p.disp || p.stn || p.name || "";
            render(g_lastStatus);
            renderRight(); /* render 不重绘列表：▶ 标记立即翻转 */
          }
          api("fm/preset", JSON.stringify({ index: idx })).then(pollNow);
        };
      });
      $("moreBtn").style.display = "none";
    }
  }
  $("moreBtn").onclick = function () { loadStations(true); };

  /* ================= 数据加载 =================
   * 按当前 Tab 懒加载：旧实现进主页一次并发 5 个请求（netsrcs/fm bands/fm presets/
   * favs/netstations），单客户端 RC 服务被灌满，状态轮询和壳页都排队 → 用户观感
   * 「加载慢」（2026-11-15 实测：页面轮询期 80 端口壳页 2~9s，无轮询 0.3~0.7s）。
   * 默认收藏 Tab 只发 1 个 favs 请求，切 Tab 再取各自数据。 */
  function loadSrcs() {
    return api("netsrcs").then(function (j) {
      if (j) { g_srcs = j; renderLeft(); renderRight(); }
    });
  }
  function loadBands() {
    /* 分页拉全（10 条/页播放态稳区）：设备 buildFmBands 已分页。
     * 2026-11-20：单页失败重试 2 次；仍失败时**保留已加载的首段**（至少含 VHF），
     * 播放页据此仍能显示频段列表；编辑器按 false 判定“不完整”并禁止保存。 */
    return new Promise(function (resolve) {
      var acc = [], off = 0, tries = 0;
      (function next() {
        api("fm/bands?off=" + off).then(function (j) {
          if (!j) {
            if (++tries <= 2) { setTimeout(next, 500); return; }
            if (acc.length) {
              g_bands = { bands: acc };
              if (g_tab === "fm") renderLeft();
            }
            resolve(false);
            return;
          }
          tries = 0;
          acc = acc.concat(j.bands || []);
          off = acc.length;
          if (!j.eof && (j.bands || []).length) { setTimeout(next, 40); return; }
          g_bands = { bands: acc };
          if (g_tab === "fm") renderLeft();
          resolve(true);
        });
      })();
    });
  }
  function loadAll() {
    if (g_tab === "fav") { loadFavs(); return; }
    if (g_tab === "net") { if (!g_srcs) loadSrcs(); loadStations(); return; }
    if (g_tab === "fm") { if (!g_bands) loadBands(); loadPresets(true); return; }
  }
  function loadStations(more) {
    /* net（播客剧集走「🌐 网收」Tab 三源树同端点；WebDav Tab v6 起不再挂播客） */
    var sel = null;
    if (g_tab === "net") sel = g_sel.net;
    if (!sel) { renderRight(); return; }
    if (!more) { g_off = 0; g_stations = []; }
    api("netstations?src=" + sel.src + "&v=" + sel.v + "&off=" + g_off)
      .then(function (j) {
        if (!j) {
          if (!more && !g_stations.length) {
            $("rightRows").innerHTML = '<div class="sec">设备忙，稍后重试</div>';
          }
          return;
        }
        g_total = j.total;
        g_stations = g_stations.concat(j.stations);
        g_off = g_stations.length;
        renderRight();
      });
  }

  /* ================= 状态渲染 ================= */
  function render(st) {
    g_lastStatus = st;
    checkAliasPending(st);
    /* 新固件能力位：旧固件不显示改名按钮，也不走 band=19 分页。 */
    var cap = !!(st.fm && typeof st.fm.aliasRev === "number" &&
                 typeof st.fm.aliasSession === "number");
    var capChanged = cap !== g_aliasCap;
    g_aliasCap = cap;
    if (capChanged && g_scr === "home" && g_tab === "fm") loadPresets(true);
    /* 缓存最近状态（5s 节流）：首屏先用缓存秒开，避免设备写 flash/导入目录的
     * 1~10s 卡顿期里页面只剩「—」像死机（2026-11-15 用户报加载慢）。 */
    var nowMs = Date.now();
    if (nowMs - g_statusCacheMs > 5000) {
      g_statusCacheMs = nowMs;
      try { localStorage.rc_status_cache = JSON.stringify({ t: nowMs, ip: g_ip, st: st }); } catch (e) {}
    }
    /* 连通态由 pollOnce 的滞回判定（pollOnline）统一裁决，render 不再改 */
    if (g_devName && $("devNameTop").textContent !== g_devName) $("devNameTop").textContent = g_devName;
    /* 独立配置屏（IA 重排）：hero 元素不在本屏 DOM——只渲染迷你条+配置信息行，
     * 清单类请求全停（互审 P1-1：防配置页每秒空发 fm/presets、wd/ls） */
    if (g_scr === "cfg") { renderMini(st); renderCfgInfo(st); return; }
    var playing = !!st.playing;
    /* v5.1 去重：声源图标前缀已上 Tab 页签，hero 徽标删除（EQ 保留在 hero-top） */
    $("eq").className = "eq" + (playing ? "" : " off");
    /* 台名主体化（用户定案 2026-11-14 + 修正「台名从固件取」+ 默认名「未知电台」）：
     * 固件 status fm.stnName 已按设备端台名链解析好（门户名>RDS>内置表——单一真源），
     * 页面只显示：台名主体+频率弱化副行；无名频率默认叫「未知电台」 */
    var mainTxt = "待机";
    var fmSub = "";
    if (st.src === "fm") {
      var khzTxt = (st.fm.khz / 1000).toFixed(1) + " MHz";
      mainTxt = st.fm.stnName || "未知电台";
      fmSub = khzTxt + " · " + (st.fm.stereo ? "🎧 立体声" : "单声道") +
        " · RSSI " + st.fm.rssi + " · SNR " + st.fm.snr;
    } else if (st.src === "net" || st.src === "dlna") mainTxt = st.net.station || "网络收音机";
    else if (st.src === "airplay") mainTxt = "AirPlay 推送中";
    $("mainTxt").textContent = mainTxt;
    var rnBtn = $("fmRename");
    if (rnBtn) rnBtn.style.display = (st.src === "fm" && g_aliasCap) ? "" : "none";
    /* 顶行右侧状态（线框定案）：FM=立体声/RSSI/SNR；网收=编码·码率 */
    if (st.src === "fm") {
      $("hinfoTxt").textContent = (st.fm.stereo ? "🎧 立体声" : "单声道") +
        " · RSSI " + st.fm.rssi + " · SNR " + st.fm.snr;
    } else if (st.net) {
      $("hinfoTxt").textContent = [st.net.codec, st.net.kbps ? st.net.kbps + " kbps" : ""].filter(Boolean).join(" · ");
    } else {
      $("hinfoTxt").textContent = "";
    }
    /* 副行：WebDAV 播放态前缀目录名；网收=流标题（编码/码率已上顶行） */
    var subParts = st.net ? [st.net.title].filter(Boolean) : [];
    if (st.wd && st.wd.cur >= 0 && st.wd.dir) subParts.unshift("📁 " + st.wd.dir);
    if (st.src === "fm") {
      /* 线框：大频率在标题下左（点击直输键盘），四参数 2×2 在右；FM 不再有副行。
       * 单位跟波段（与频率键盘 openFe 同口径）：bandId 0=VHF → MHz 一位小数；
       * 其余 AM 族（MW/LW/SW）→ **kHz 原值不换算**（用户报 639kHz 被显示成 0.7MHz） */
      var fIsVhf = st.fm.bandId === 0;
      $("hfreqBig").innerHTML = '<span class="fnum">' +
        (fIsVhf ? (st.fm.khz / 1000).toFixed(1) : String(st.fm.khz)) +
        "</span><small>" + (fIsVhf ? "MHz" : "kHz") + "</small>";
      $("hfreqBig").onclick = openFe;
      $("subTxt").textContent = "";
      $("subTxt").style.display = "none";
    } else {
      $("subTxt").style.display = "";
      $("subTxt").textContent = subParts.join(" · ");
    }
    if (document.activeElement !== $("vol")) {
      var v = st.vol == null ? 0 : st.vol;
      $("vol").value = v; $("volTxt").textContent = v;
    }
    /* 播放/暂停按钮：net/dlna 源可 ⏸（播客剧集同走 netradio） */
    var pauseable = st.src === "net" || st.src === "dlna";
    $("btnPP").className = "ppbtn" + (pauseable ? "" : " hide");
    $("btnPP").textContent = playing ? "⏸" : "▶";
    /* 睡眠定时常驻收缩：胶囊显示剩余分钟（无定时=「⏱ 睡眠」） */
    {
      var remain = st.sleep && st.sleep.remain > 0 ? Math.ceil(st.sleep.remain / 60) : 0;
      $("sleepChip").textContent = remain ? "⏱ " + remain + "分" : "⏱ 睡眠";
      $("sleepChip").className = "sleepchip" + (remain ? " on" : "");
    }
    /* 播放进度条（播客/WebDAV 文件；直播 dur=0 自动隐藏） */
    updateSeekRow(st);
    /* 频段切换后左列高亮跟随 + 预置台刷新 + fm 控制行数值（2026-11-17 重做：
     * ①乐观选中在设备确认到目标波段后清账（高亮转 status 判据）
     * ②仅「波段变化才重拉预置」+ loadPresets 内部节流——SSE 250ms 推流下原
     *   实现每拍 render 都 loadPresets=4req/s 刷设备） */
    if (g_bands && g_tab === "fm") {
      if (g_fmBandPending >= 0 && st.fm) {
        if (st.fm.band === fmBandNameOf(g_fmBandPending)) g_fmBandPending = -1;
      }
      renderLeft();
      if (g_fmBandPending < 0 && st.fm && st.fm.band !== g_presetsBand) loadPresets(true);
    }
    if (g_scr === "home") pollWd(st); /* WebDav 状态机（互审 P1-1：仅主页跑，配置屏不发 ls） */
    renderRight();
    renderFmSet();
  }
  /* 独立配置屏的迷你播放条+设备信息行（互审 P1-2：st 已非空由调用方保证） */
  function renderMini(st) {
    var name = "待机";
    if (st.src === "fm") name = st.fm.stnName || "未知电台";
    else if (st.src === "net" || st.src === "dlna") name = st.net.station || "网络收音机";
    else if (st.src === "airplay") name = "AirPlay 推送中";
    $("mbName").textContent = name;
    $("mbSub").textContent = st.src === "fm"
      ? (st.fm.khz / 1000).toFixed(1) + " MHz" + (st.playing ? " · 播放中" : " · 已暂停")
      : (st.net && st.net.codec ? st.net.codec + " · " : "") + (st.playing ? "播放中" : "已暂停");
    $("mbPP").textContent = st.playing ? "⏸" : "▶";
  }
  function renderCfgInfo(st) {
    /* 设备信息=次要信息（用户定案 2026-11-15）：放顶栏标题前小字体，不占子项内容区 */
    var el = document.getElementById("cfgTitleInfo");
    if (el) el.textContent = "IP " + st.ip + " · v" + st.fw +
      " · " + (st.wifi ? st.wifi.rssi : "—") + "dBm · " + st.src;
  }

  /* ================= 收音机播放控制行（hero 内；src=fm 才显示） ================= */
  var DEN_STEPS = [0, 1, 2, 4, 8, 12, 16, 24, 31];
  var SQ_STEPS = [0, 3, 5, 10, 15, 20, 30, 40, 63];
  function renderFmSet() {
    /* 数值刷新：播放卡内 fmCtl chips（步进/频宽/降噪/静噪 当前值） */
    var fm = g_lastStatus && g_lastStatus.fm ? g_lastStatus.fm : null;
    if (!fm) return;
    /* 单位显示：步进=kHz（9k/100k…）；频宽=真实带宽（bwTxt 固件查表：AUTO/110K/6.0K…），
     * 旧固件无 bwTxt 时回退档位号 */
    $("fsStep").innerHTML = "步进 <b>" + fm.step + "K</b>";
    $("fsBw").innerHTML = "频宽 <b>" + (fm.bwTxt || fm.bw) + "</b>";
    $("fsDen").innerHTML = "降噪 <b>" + fm.den + "</b>";
    $("fsSq").innerHTML = "静噪 <b>" + fm.sq + "</b>";
    /* 上一个/下一个可用态随模式判据：seek=扫描中禁用；manual=有步进且非扫描；
     * list=当前频率在预置表中有相邻 */
    var hasPrev = false, hasNext = false;
    if (fmMode === "seek") {
      hasPrev = hasNext = !fm.seeking;
    } else if (fmMode === "manual") {
      hasPrev = hasNext = !!fm.step && !fm.seeking;
    } else if (g_presets && g_presets.length) {
      for (var i = 0; i < g_presets.length; i++) {
        if (g_presets[i].khz < fm.khz) hasPrev = true;
        if (g_presets[i].khz > fm.khz && !hasNext) hasNext = true;
      }
    }
    $("fsPrev").disabled = !hasPrev;
    $("fsNext").disabled = !hasNext;
    /* 按钮文案随模式（无空格省行宽；seek=芯片方向搜台找信号不存表；manual=±1 步进格微调） */
    $("fsPrev").innerHTML = fmMode === "seek" ? "◀搜台" : fmMode === "manual" ? "◀微调" : "◀上一台";
    $("fsNext").innerHTML = fmMode === "seek" ? "搜台▶" : fmMode === "manual" ? "微调▶" : "下一台▶";
    /* 显示控制：src=fm 时收音机专属控件（四设置 chip+模式行）才随播放卡呈现 */
    var fmVis = g_lastStatus.src === "fm" ? "" : "none";
    $("fmFreqRow").style.display = fmVis;
    $("fmCtl").style.display = fmVis;
  }
  /* ===== 模式切换（用户定案 2026-11-14：与收音机一致——上一个/下一个随模式变语义）=====
   * seek=自动搜索（芯片方向搜台找信号，不存表）/ manual=手动（±1 步进格微调）/
   * list=电台列表（预置台跳转，默认） */
  var fmMode = "list";
  function setFmMode(m) {
    fmMode = m;
    var chips = document.querySelectorAll("#fmCtl .mchip");
    for (var i = 0; i < chips.length; i++)
      chips[i].className = "mchip" + (chips[i].getAttribute("data-m") === m ? " on" : "");
    renderFmSet();
  }
  (function bindFmMode() {
    var chips = document.querySelectorAll("#fmCtl .mchip");
    for (var i = 0; i < chips.length; i++)
      chips[i].onclick = function () { setFmMode(this.getAttribute("data-m")); };
  function fmHop(dir) {
    var fm = g_lastStatus && g_lastStatus.fm ? g_lastStatus.fm : null;
    if (!fm) return;
    if (fmMode === "seek") {
      api("fm/seek", JSON.stringify({ dir: dir > 0 ? "up" : "down" })).then(pollNow);
    } else if (fmMode === "manual") {
      if (!fm.step) return toast("当前波段无步进，不能微调");
      /* 本地立即回显目标频率（越界 400 由 api() toast，pollNow 后真状态覆盖） */
      fm.khz += dir * fm.step;
      render(g_lastStatus);
      api("fm/tune", JSON.stringify({ khz: fm.khz })).then(pollNow);
    } else {
      presetHop(dir);
    }
  }
  $("fsPrev").onclick = function () { fmHop(-1); };
  $("fsNext").onclick = function () { fmHop(1); };
  function presetHop(dir) {
    /* 预置台导航：当前频率相邻预置（fm/presets 已按 khz 升序返回非空位） */
    var cur = g_lastStatus && g_lastStatus.fm ? g_lastStatus.fm.khz : 0;
    if (!g_presets || !g_presets.length || !cur) return toast("无预置台可导航");
    var target = null;
    if (dir < 0) {
      for (var i = g_presets.length - 1; i >= 0; i--)
        if (g_presets[i].khz < cur) { target = g_presets[i]; break; }
    } else {
      for (var i = 0; i < g_presets.length; i++)
        if (g_presets[i].khz > cur) { target = g_presets[i]; break; }
    }
    if (!target) return toast(dir < 0 ? "已是最低预置" : "已是最高预置");
    api("fm/preset", JSON.stringify({ index: target.index })).then(pollNow);
  }
  /* 设置 chips 点击循环 */
  function cycleIn(arr, cur) {
    for (var i = 0; i < arr.length; i++) if (arr[i] > cur) return arr[i];
    return arr[0]; /* 到顶回最小 */
  }
  $("fsStep").onclick = function () {
    /* 步进循环：当前波段可选步进表（fm/bands steps） */
    var fm = g_lastStatus && g_lastStatus.fm;
    var bd = g_bands && fm ? g_bands.bands[fm.bandId] : null; /* 互审 P2-6：bandId 数字下标（band 是名称串恒 undefined=步进不换档既有缺陷） */
    var steps = (bd && bd.steps && bd.steps.length) ? bd.steps : [fm.step];
    var next = cycleIn(steps, fm.step);
    api("fm/step", JSON.stringify({ khz: next }));
  };
  $("fsBw").onclick = function () {
    /* 表长回绕：bwN=当前调制带宽表长（FM5/AM7/SSB6，status 下发）；旧固件无 bwN 回退 %16 */
    var fm = g_lastStatus && g_lastStatus.fm ? g_lastStatus.fm : null;
    if (!fm) return;
    var n = fm.bwN || 16;
    api("fm/bw", JSON.stringify({ idx: (fm.bw + 1) % n }));
  };
  $("fsDen").onclick = function () {
    var next = cycleIn(DEN_STEPS, g_lastStatus && g_lastStatus.fm ? g_lastStatus.fm.den : 0);
    api("fm/den", JSON.stringify({ db: next }));
  };
  $("fsSq").onclick = function () {
    var next = cycleIn(SQ_STEPS, g_lastStatus && g_lastStatus.fm ? g_lastStatus.fm.sq : 0);
    api("fm/squelch", JSON.stringify({ db: next }));
  };
})();

  /* ================= 频率改名（独立 freqalias 表；新固件能力位） ================= */
  function utf8Bytes(s) {
    try { return new TextEncoder().encode(s).length; } catch (e) {}
    try { return encodeURIComponent(s).replace(/%[0-9A-F]{2}/g, "x").length; } catch (e2) {}
    return String(s).length;
  }
  function clipUtf8Bytes(s, max) {
    var a = Array.from(String(s || "")), out = a.join("");
    while (a.length && utf8Bytes(out) > max) {
      a.pop();
      out = a.join("");
    }
    return out;
  }
  function fmFreqTitle(khz) {
    if (khz < 30000) return khz + " kHz";
    return (khz / 1000).toFixed(3).replace(/0+$/, "").replace(/\.$/, "") + " MHz";
  }
  function updateRnCount() {
    var inp = $("rnInput");
    if (!inp) return;
    var v = inp.value;
    if (!g_rnIme) {
      var clipped = clipUtf8Bytes(v, 48);
      if (clipped !== v) { v = clipped; inp.value = v; }
    }
    var n = utf8Bytes(v);
    $("rnCount").textContent = n + "/48 字节";
    var bad = /[\\"]/.test(v) || /[\x00-\x1f\x7f]/.test(v);
    var ok = !g_rnBusy && v.trim().length > 0 && n <= 48 && !bad;
    $("rnSave").disabled = !ok;
    $("rnClear").disabled = g_rnBusy || !(g_rnCtx && g_rnCtx.alias);
  }
  function openRename() {
    var st = g_lastStatus;
    if (!st || st.src !== "fm" || !st.fm) { toast("请先切到收音机"); return; }
    if (!g_aliasCap) { toast("固件需升级后才支持频率改名"); return; }
    var nm = st.fm.stnName || "";
    if (nm === "未知电台") nm = "";
    g_rnCtx = { band: st.fm.bandId, khz: st.fm.khz, alias: !!st.fm.alias };
    g_rnIme = false;
    g_rnBusy = false;
    $("rnTitle").textContent = "给 " + fmFreqTitle(st.fm.khz) + " 命名";
    $("rnInput").value = nm;
    $("rnHint").textContent = g_rnCtx.alias
      ? "当前是自定义台名；恢复默认=删除别名"
      : "保存后同步到设备台名与预置列表";
    $("rnClear").style.display = g_rnCtx.alias ? "" : "none";
    $("rnWrap").style.display = "flex";
    updateRnCount();
    setTimeout(function () { try { $("rnInput").focus(); $("rnInput").select(); } catch (e) {} }, 30);
  }
  function closeRename() {
    $("rnWrap").style.display = "none";
    g_rnBusy = false;
    g_rnIme = false;
    g_rnCtx = null;
  }
  function submitRename(clear) {
    if (g_rnBusy) return;
    var ctx = g_rnCtx;
    if (!ctx) return;
    var name = clear ? "" : String($("rnInput").value || "").trim();
    if (!clear) {
      if (!name) { toast("请输入台名"); return; }
      if (utf8Bytes(name) > 48) { toast("台名超 48 字节"); return; }
      if (/[\\"]/.test(name) || /[\x00-\x1f\x7f]/.test(name)) {
        toast("台名不支持引号/反斜杠/换行");
        return;
      }
    }
    g_rnBusy = true;
    updateRnCount();
    api("freqalias", JSON.stringify({ band: ctx.band, khz: ctx.khz, name: name })).then(function (j) {
      g_rnBusy = false;
      if (!j) { updateRnCount(); return; }
      closeRename();
      g_aliasPending = {
        session: j.session, rev: j.rev, band: ctx.band, khz: ctx.khz,
        clear: !!clear, name: name, t: Date.now()
      };
      var st = g_lastStatus;
      if (st && st.fm && st.fm.bandId === ctx.band && st.fm.khz === ctx.khz) {
        if (!clear) { st.fm.stnName = name; st.fm.alias = true; }
        render(st);
      }
      if (!clear) {
        (g_presets || []).forEach(function (p) {
          if (p && p.khz === ctx.khz) p.disp = name;
        });
        renderRight();
      }
      toast(clear ? "已保存，正在恢复默认" : "已保存，正在同步");
      pollNow();
    });
  }
  function checkAliasPending(st) {
    if (!g_aliasPending || !st || !st.fm) return;
    var p = g_aliasPending;
    var ses = st.fm.aliasSession;
    /* 0/undefined=本次状态锁超时或旧固件，不能当“设备重启” */
    if (typeof ses === "number" && ses > 0 && ses !== p.session) {
      g_aliasPending = null; /* 设备重启：旧 session 不认，避免误报已生效 */
      toast(p.clearAll ? "设备已重启，请重试清空" : "设备已重启，请确认台名");
      return;
    }
    if (typeof ses === "number" && ses > 0 && ses === p.session &&
        st.fm.aliasRev >= p.rev) {
      g_aliasPending = null;
      toast(p.clearAll ? "频率别名已清空" : (p.clear ? "已恢复默认台名" : "台名已生效"));
      if (p.clearAll) {
        var am = document.getElementById("fmAliasMsg");
        if (am) am.textContent = "已清空";
      }
      g_presetsDirty = true;
      if (g_scr === "home") loadPresets(true);
      return;
    }
    if (Date.now() - p.t > 5000) {
      g_aliasPending = null;
      if (p.clearAll) {
        var am2 = document.getElementById("fmAliasMsg");
        if (am2) am2.textContent = "清空未确认，请重试";
      }
      toast(p.clearAll ? "清空已提交，设备未确认，请重试" : "已保存，设备未确认，请重试或刷新");
    }
  }

  function loadPresets(force) {
    /* 节流（2026-11-17）：SSE 250ms 推流下 render 每拍都调 → 原实现=4req/s 刷设备+
     * 重建右列 DOM；非强制 1.5s 一拉，强制（进 Tab/首载）立即。
     * 新固件（aliasRev 能力位）走 band 分页；旧固件保留无参路径（ALL 尤其不能请求
     * band=19——旧固件会 400）。 */
    var now = Date.now();
    if (!force && now - g_presetsTs < 1500) return;
    g_presetsTs = now;
    var myGen = ++g_presetsReqGen;
    if (g_aliasCap) {
      var bid = g_fmBandPending >= 0 ? g_fmBandPending
        : (g_lastStatus && g_lastStatus.fm ? g_lastStatus.fm.bandId : -1);
      if (bid < 0) return;
      fetchPresetsBand(bid).then(function (res) {
        if (myGen !== g_presetsReqGen) return; /* 切设备/波段后的迟到响应 */
        if (!res.ok) return; /* 完整成功才发布；失败保留旧列表 */
        g_presets = res.list;
        g_presetsBand = fmBandNameOf(bid);
        g_presetsDirty = false;
        renderRight();
        renderFmSet();
      });
      return;
    }
    api("fm/presets").then(function (j) {
      if (myGen !== g_presetsReqGen) return;
      if (j) {
        g_presets = j.presets || [];
        g_presetsBand = j.band || g_presetsBand; /* 无参响应带 band 名（归属账） */
        g_presetsDirty = false;
        renderRight(); renderFmSet();
      }
    });
  }
  /* 目标波段预置分页拉全（12 条/页）。返回 {ok,list}：任一页重试后仍失败=ok:false，
   * 调用方不得把部分结果当完整列表发布（防缺台/旧缓存污染 stn）。 */
  function fetchPresetsBand(bandId) {
    return new Promise(function (resolve) {
      var acc = [], off = 0, tries = 0;
      (function next() {
        api("fm/presets?band=" + bandId + "&off=" + off).then(function (j) {
          if (!j) {
            if (++tries <= 2) { setTimeout(next, 500); return; }
            resolve({ ok: false, list: acc });
            return;
          }
          tries = 0;
          acc = acc.concat(j.presets || []);
          off = acc.length;
          if (!j.eof && (j.presets || []).length) { setTimeout(next, 40); return; }
          resolve({ ok: true, list: acc });
        });
      })();
    });
  }
  function fmBandNameOf(bandId) {
    var bl = (g_bands && g_bands.bands) || [];
    for (var i = 0; i < bl.length; i++) if (bl[i].id === bandId) return bl[i].name;
    return "?";
  }

  /* 上次状态秒开（24h 内有效）：设备忙/写 flash 时首屏不再空等 */
  function renderCachedStatus() {
    try {
      var c = JSON.parse(localStorage.rc_status_cache || "null");
      if (c && c.st && c.ip === g_ip && Date.now() - c.t < 86400000) render(c.st);
    } catch (e) {}
  }

  /* 状态轮询：单飞（上一拍未回不发下一拍）+ 完成后自调度 1s 间隔。
   * 旧 setInterval 在设备偶发 3s+ 尖峰时会堆叠请求（单客户端 RC 服务排队/超时
   * → 假离线横跳，2026-11-15 用户实锤）。 */
  /* 操作后立即快刷：绕过退避/播放态降频。旧版单发一拍 150ms 赌不赢设备端翻名链
   * （intent 派发+本地输入保护窗 500ms+跨源切页动画 250ms+doPlay 停流前奏=300ms~1.5s），
   * 扑空后回落播放态 2.5s=页面滞后数秒（用户报障「点台几秒才切换」）。
   * 改窗口期连拍：操作后 2s 内 ~300ms 一拍（单飞防堆叠），窗过回落正常节奏 */
  /* ===== SSE 事件流（2026-11-17 提速批）=====
   * 设备 /api/rc/events 长连接：250ms 拍内状态变化即推（data: 全量快照），
   * 页面即时 render——操作回显从「等轮询 150~300ms」降到 ~30ms 级。
   * EventSource 原生自动重连；断流期轮询降级为 5s 兜底不失明；设备只允许
   * 1 条事件流（第二标签页连不上→回退轮询，功能不受影响）。 */
  var g_es = null;
  var g_esTimer = null;
  var g_esUrl = "";
  function startEvents() {
    if (typeof EventSource === "undefined" || !g_ip) { stopEvents(); return; }
    var url = "http://" + g_ip + ":8123/api/rc/events?xrc=1";
    /* 去重：启动/切屏/显示钩子可能连续调用；同一 URL 已 OPEN/CONNECTING 不再重建
     * （设备只有 1 个事件流槽，重复 ATTACH 会 503 并把 SSE 打回轮询） */
    if (g_es && g_es.readyState !== 2 && g_esUrl === url) return;
    stopEvents();
    g_esUrl = url;
    try {
      g_es = new EventSource(url);
    } catch (e) { g_es = null; return; }
    window.__rcES = g_es; /* 诊断口（现场排查事件流状态；无副作用） */
    g_es.onmessage = function (ev) {
      try {
        var st = JSON.parse(ev.data);
        if (st && st.ok) { pollOnline(true); render(st); }
      } catch (e) {}
    };
    /* 保活（2026-11-17 回归实锤）：EventSource 对非 200 响应按规范判 fail=CLOSED
     * 且不自动重连——设备单事件流槽短暂的 503（旧连接 FIN 未消费）会让 SSE 永久死。
     * 5s 巡检：CLOSED 时重建（此时页面已退化为轮询兜底，不丢功能） */
    if (g_esTimer) clearInterval(g_esTimer);
    g_esTimer = setInterval(function () {
      if (!g_es || g_es.readyState === 2) startEvents();
    }, 5000);
  }
  function stopEvents() {
    if (g_esTimer) { clearInterval(g_esTimer); g_esTimer = null; }
    if (g_es) { try { g_es.close(); } catch (e) {} g_es = null; }
    g_esUrl = "";
  }

  var g_pollASAP = false;
  var g_fastUntil = 0;
  function pollNow() {
    g_pollASAP = true;
    g_fastUntil = Date.now() + 2000;
    if (!g_pollBusy) pollOnce();
  }
  function pollOnce() {
    if (g_pollBusy) return;
    /* 隐藏（含桌面托盘显式钩子）即停：在途请求完成后也不得续拍，
     * 否则 1s 轮询链会把设备 RC 永久钉在 busy，5min 空闲回收失效 */
    if (document.hidden || g_forceHidden) return;
    if (g_listLoading > 0 && !g_pollASAP) {
      /* 列表批量装载期：通道让给列表请求，400ms 后再看 */
      g_pollTimer = setTimeout(pollOnce, 400);
      return;
    }
    g_pollBusy = true;
    var t0 = Date.now();
    api("status", undefined, { silent: true }).then(function (st) {
      g_pollBusy = false;
      var asap = g_pollASAP;
      g_pollASAP = false;
      g_lastPollMs = Date.now() - t0;
      if (st) { pollOnline(true); render(st); }
      else pollOnline(false);
      if ((g_scr === "home" || g_scr === "cfg") && !document.hidden && !g_forceHidden) {
        /* 播放态网络栈窄（列表小包优先）→ 2.5s 让路；设备慢自适应退避；上传 3s；
         * asap=操作后首拍（150ms）；fast=快刷窗（~300ms 连拍 2s，覆盖设备翻名延迟）；
         * SSE 在持 → 5s 兜底（事件流推变化，轮询只防断流失明——2026-11-17 提速批） */
        var sseOn = g_es && g_es.readyState === 1;
        var fast = Date.now() < g_fastUntil;
        var period = g_txtUploading ? 3000
          : (asap ? 150
          : (fast ? 300
          : (sseOn ? 5000
          : (g_lastPollMs > 1200 ? Math.min(3000, 1000 + g_lastPollMs)
          : (st && st.playing ? 2500 : 1000)))));
        var wait = period - (Date.now() - t0);
        var minWait = (asap || fast) ? 80 : 250;
        if (wait < minWait) wait = minWait; /* 慢响应后不空转连发 */
        g_pollTimer = setTimeout(pollOnce, wait);
      }
    });
  }

  /* ================= 频率直输浮窗（FM/AM 全波段；行业模式=Kenwood DIRECT 十键直入 +
   * KiwiSDR 点频率弹框；自由串式键入）。双单位：MHz（可带小数点）/ kHz（纯整数），
   * 提交统一 kHz 化 → 静态波段表（同步源 lib/RadioBands/RadioBands.cpp RADIO_BANDS，
   * 19 段 id/lo/hi；SW 段间重叠取表序第一命中）匹配 → 跨段先 fm/band 切段再 fm/tune。
   * 默认单位跟随当前波段（VHF=MHz 其余=kHz），单位切换清空输入。 ================= */
  var FE_BANDS = [
    {id: 0, lo: 64000, hi: 108000}, {id: 1, lo: 153, hi: 513}, {id: 2, lo: 531, hi: 1701},
    {id: 3, lo: 1700, hi: 3500}, {id: 4, lo: 3500, hi: 4000}, {id: 5, lo: 4000, hi: 5500},
    {id: 6, lo: 5500, hi: 6500}, {id: 7, lo: 6500, hi: 7300}, {id: 8, lo: 7200, hi: 8000},
    {id: 9, lo: 9000, hi: 11000}, {id: 10, lo: 11100, hi: 13000}, {id: 11, lo: 13000, hi: 14000},
    {id: 12, lo: 14000, hi: 15000}, {id: 13, lo: 15000, hi: 17000}, {id: 14, lo: 17000, hi: 18000},
    {id: 15, lo: 20000, hi: 21400}, {id: 16, lo: 21400, hi: 22800}, {id: 17, lo: 26000, hi: 28000},
    {id: 18, lo: 28000, hi: 30000}
  ];
  var feMode = "mhz"; /* "mhz"（可带小数点）| "khz"（纯整数） */
  var feStr = "";     /* 键入串：mhz ≤6 字符 / khz ≤5 位 */
  function openFe() {
    if (!g_lastStatus || g_lastStatus.src !== "fm") { toast("仅收音机（FM/AM）源可用"); return; }
    /* 默认单位跟随当前波段：bandId 0=VHF(FM) → MHz，其余 AM 族 → kHz */
    feMode = (g_lastStatus.fm && g_lastStatus.fm.bandId === 0) ? "mhz" : "khz";
    feStr = "";
    feDisarmAuto();
    $("feWrap").style.display = "";
    feRender();
  }
  function closeFe() { feDisarmAuto(); $("feWrap").style.display = "none"; }
  function feSwitch(u) {
    if (feMode === u) return;
    /* 切单位不清空（用户定案「输完数字再定单位」）：纯整数串原样保留（639 切 kHz=639 kHz）；
     * 含小数的串切到 kHz 按数值换算（90.5 MHz → 90500 kHz），保证解析语义正确 */
    if (u === "khz" && feStr.indexOf(".") >= 0) {
      var v = parseFloat(feStr);
      if (!isNaN(v)) feStr = String(Math.round(v * 1000));
    }
    feMode = u;
    if (feStr.length > (feMode === "mhz" ? 6 : 5)) feStr = feStr.slice(0, feMode === "mhz" ? 6 : 5);
    feRender();
  }
  function feRender() {
    var uk = document.querySelector('#fePad [data-u="khz"]');
    var um = document.querySelector('#fePad [data-u="mhz"]');
    uk.className = "fe-f" + (feMode === "khz" ? " fe-f-on" : "");
    um.className = "fe-f" + (feMode === "mhz" ? " fe-f-on" : "");
    $("feSlots").innerHTML = '<span class="fe-d' + (feStr ? "" : " fe-empty") + '">' + (feStr || "_") + "</span>" +
      '<span class="fe-u-lbl">' + (feMode === "mhz" ? "MHz" : "kHz") + "</span>";
  }
  function feKey(d) {
    if (feStr.length >= (feMode === "mhz" ? 6 : 5)) return;
    feStr += String(d);
    feRender();
    feArmAuto();
  }
  function feDot() {
    if (feMode !== "mhz") return; /* kHz 模式小数点无意义，静默忽略 */
    if (feStr.indexOf(".") >= 0 || !feStr) return; /* 重复点/开头点忽略 */
    feStr += ".";
    feRender();
    feArmAuto();
  }
  function feBs() {
    feStr = feStr.slice(0, -1);
    feRender();
    feArmAuto();
  }
  function feClear() {
    feStr = "";
    feDisarmAuto();
    feRender();
  }
  function feFindBand(khz) {
    for (var i = 0; i < FE_BANDS.length; i++)
      if (khz >= FE_BANDS[i].lo && khz <= FE_BANDS[i].hi) return FE_BANDS[i].id;
    return null;
  }
  /* 3s 无输入自动确认（用户定案）：静默规则=匹配不到波段不报错不重复（输一半停顿不打扰），
   * 手动「调谐」才报错提示；自动后串保留+不再自动（再键入重新计时） */
  var feAutoTimer = null;
  var feAutoFired = false;
  function feDisarmAuto() {
    if (feAutoTimer) { clearTimeout(feAutoTimer); feAutoTimer = null; }
    feAutoFired = false;
  }
  function feArmAuto() {
    feDisarmAuto();
    if (!feStr) return;
    feAutoTimer = setTimeout(function () {
      feAutoTimer = null;
      if (feAutoFired || !feStr) return;
      feAutoFired = true;
      feTryTune(true);
    }, 3000);
  }
  function feTryTune(silent) {
    var khz;
    if (feMode === "mhz") {
      var v = parseFloat(feStr);
      if (!feStr || isNaN(v) || v <= 0) {
        if (!silent) toast("请输入频率数值");
        return;
      }
      khz = Math.round(v * 1000);
    } else {
      if (!feStr) { if (!silent) toast("请输入频率"); return; }
      khz = parseInt(feStr, 10);
    }
    var bid = feFindBand(khz);
    if (bid == null) {
      if (!silent) toast("该频率不在任何波段范围");
      return;
    }
    var cur = g_lastStatus && g_lastStatus.fm ? g_lastStatus.fm.bandId : -1;
    var go = function () {
      api("fm/tune", JSON.stringify({ khz: khz })).then(function (j) {
        /* 不关浮窗（用户定案）：保留输入串继续微调输入，由用户主动 ✕/遮罩关闭 */
        if (j) pollNow();
      });
    };
    if (bid === cur) go();
    else api("fm/band", JSON.stringify({ band: bid })).then(function (j) {
      if (j) setTimeout(go, 450); /* 切段落定裕量（设备直调/两段式均即刻） */
    });
  }
  function feOk() { feTryTune(false); }
  function feBind() {
    var w = $("feWrap");
    w.addEventListener("click", function (e) {
      var t = e.target;
      if (t === w) { closeFe(); return; } /* 点遮罩=取消 */
      if (t.id === "feX") { closeFe(); return; }
      var a = t.getAttribute;
      var u = a && t.getAttribute("data-u");
      if (u) { feSwitch(u); feArmAuto(); return; } /* 单位切换（数字串保留）后按新单位重新计时 */
      if (a && t.getAttribute("data-clear")) { feClear(); return; }
      if (a && t.getAttribute("data-d") != null) { feKey(t.getAttribute("data-d")); return; }
      if (a && t.getAttribute("data-dot")) { feDot(); return; }
      if (a && t.getAttribute("data-bs")) { feBs(); return; }
      if (a && t.getAttribute("data-ok")) { feOk(); return; }
    });
    $("feX").onclick = closeFe;
  }
  feBind();

  /* 频率改名弹窗绑定（新固件能力位在 render 里控制 ✎ 显隐） */
  $("fmRename").onclick = openRename;
  $("rnX").onclick = closeRename;
  $("rnCancel").onclick = closeRename;
  $("rnSave").onclick = function () { submitRename(false); };
  $("rnClear").onclick = function () { submitRename(true); };
  $("rnWrap").addEventListener("click", function (e) {
    if (e.target === $("rnWrap")) closeRename();
  });
  /* 解析弹窗：点暗底/ESC 关闭（关闭语义=podModalClose，解析中=取消） */
  $("ppWrap").addEventListener("click", function (e) {
    if (e.target === $("ppWrap")) podModalClose();
  });
  $("rnInput").addEventListener("compositionstart", function () { g_rnIme = true; });
  $("rnInput").addEventListener("compositionend", function () { g_rnIme = false; updateRnCount(); });
  $("rnInput").addEventListener("input", updateRnCount);
  $("rnInput").addEventListener("keydown", function (e) {
    if (e.key === "Escape") { closeRename(); return; }
    if (e.key === "Enter" && !g_rnIme && !e.isComposing) {
      e.preventDefault();
      submitRename(false);
    }
  });

  /* ================= 轮询调度（主页/配置屏+前台才跑） ================= */
  function pollGate() {
    clearTimeout(g_pollTimer);
    g_pollTimer = null;
    /* 不重置 g_pollBusy：在途请求完成后的回调会按当前屏/可见性决定是否续拍，
     * 强清会造出两条并行轮询链 */
    var hid = document.hidden || g_forceHidden;
    if (hid) {
      /* 后台：同步释放 SSE。设备只允许 1 条事件流，且事件流会让 RC 常驻 busy
       * （5min 空闲自拆回收失效）——手机切后台/桌面托盘隐藏时必须主动断开，
       * 否则占死唯一槽、把其它客户端挤成轮询（2026-11-19 桌面托盘方案 §7）。 */
      stopEvents();
    } else if (g_scr === "home") {
      /* 回前台（且停在主页）：立即重连 SSE；startEvents 自带 stopEvents 去重 */
      startEvents();
    }
    if ((g_scr === "home" || g_scr === "cfg") && !hid) {
      pollOnce();
    }
  }
  document.addEventListener("visibilitychange", pollGate);

  /* ================= 启动 ================= */
  $("volTxt").textContent = "—";
  $("devNameTop").textContent = g_devName || "设备";
  showScreen(g_scr);
  if (g_scr === "home") {
    renderCachedStatus();
    pollOnce();
    loadAll();
    /* 后台标签页/桌面隐藏态启动不抢设备唯一 SSE 槽；可见后 pollGate 会拉起 */
    if (!document.hidden && !g_forceHidden) startEvents(); /* 2026-11-17 提速批；hostIsDev 直进 home */
  }
  /* 发现页启动态由 showScreen("dev")→verifyDevStates() 统一处理（自动扫描或无记忆设备
   * 的逐台探测都在那里；此块原先的"静默预探"已并入，避免双路探测打架） */
})();
