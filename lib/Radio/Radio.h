/**
 * @file Radio.h
 * @brief SI4732 收音机驱动封装层（PU2CLR SI4735 库 + FreeRTOS 任务）
 *
 * 架构（docs/收音机功能方案.md v19 命令协议 + docs/收音机交互方案v2.md v2.1 交互）：
 *   - radioTask 独占 I2C/Wire 与 SI4735 实例；UI 只经命令队列/调谐槽投递、
 *     经 radio_get_status() 读快照，绝不直接碰硬件
 *   - 页面生命周期：radio_cmd_page_enter() 返回会话代际，radio_cmd_page_leave(gen)
 *     校验后代际失效；页面离开/进入经 pending 原子槽（claim 协议）
 *   - 双静音状态：userMuted（用户）|| tuneMuted（调谐临时）→ applyAudioStateLocked()
 *   - v2：20 波段表（RadioBandId）、调制模式（RadioMod）、带宽/增益/降噪/静噪
 *     档位按波段记忆、电台列表每波段 20 台（NVS blob）、自动搜索存台
 * 本模块不包含 LVGL（UI 在 lib/RadioUI）。
 */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "RadioLogic.h"

/* ===== 状态快照（UI 唯一数据源） ===== */
struct RadioStatus
{
    bool ready;         /* 芯片探测完成 */
    bool powered;       /* SI4732 上电状态（!powerDown；网络收音机互斥显示用） */
    bool seeking;       /* 分步扫描进行中 */
    uint8_t band;       /* RadioBandId（波段表 idx） */
    uint8_t mod;        /* RadioMod（当前调制模式） */
    uint32_t freqKhz;   /* 当前频率（统一 kHz） */
    uint16_t stepKhz;
    int16_t rssi;       /* dBμV */
    int16_t snr;        /* dB */
    bool stereo;        /* 检测到立体声导频 && !forceMono（仅 FM） */
    bool muted;         /* 用户静音（userMuted） */
    uint8_t volume;     /* 0~31 全局音量（VolumeMap 真源；芯片侧映射 0~63） */
    bool rdsSynced;
    bool rdsValid;
    char rdsName[25];   /* 台名拷贝：RDS PS 最长 8 字节，预留中文演示/扩展名 */
    char rdsText[65];   /* RadioText 拷贝（2A 组 ≤64B，v2.14：信息条跑马灯内容源） */
    uint8_t bwIdx;      /* 当前调制模式带宽表 idx（radioBwTable） */
    /* 增益/降噪/静噪（自由值方案 §3.3；值域常量见 RadioLogic.h） */
    bool gainAgc;       /* true=AGC 自动；false=手动指数 gainVal */
    uint8_t gainVal;    /* 手动 AGC 指数（FM 0-26 / AM·SSB 0-37，0=最大增益） */
    uint8_t denDb;      /* 降噪=软静音最大衰减 dB（0-31，0=关） */
    uint8_t squelchDb;  /* 静噪=软静音 SNR 门限 dB（FM 0-15 / AM·SSB 0-63，0≈不触发） */
    uint8_t seekThr[4]; /* 搜台停台阈值 [0]=FM RSSI [1]=FM SNR [2]=AM RSSI [3]=AM SNR（0-127，六项优化方案 §A） */
    int16_t bfoHz;      /* SSB 拍频（±RADIO_BFO_MAX_HZ） */
    uint8_t searchMode; /* SearchMode（主界面旋转语义） */
    bool forceMono;     /* FM 强制单声道 */
    int8_t presetIdx;   /* 当前选中台号（1 基；0=未选） */
    uint16_t seekDone;  /* 扫描进度：已扫步数 */
    uint16_t seekTotal; /* 扫描进度：候选总数 */
    /* §25 搜台反馈/电台管理（互审 P0-1/P0-2：与 seeking 同一临界区落，UI 只读快照） */
    bool seekAuto;      /* 本次（或最近一次）扫描=自动搜索存台；seekFinish 不清，保到下次 seekStart */
    bool seekCompleted; /* 扫描自然完成（stop/round 出口）；cancel/离页=false（完成 toast 依据） */
    uint8_t autoscanFound; /* 自动搜索存台已存台数（seekStart 清零） */
    bool autoscanFull;     /* 批2：本次扫描遇「列表已满新台拒存」（收尾清；UI 完成文案分流——
                            * 不再让满表误报「未发现新台」，互审 C-P2-1） */
    uint16_t presetVer;    /* 预置表版本（存/删/清/重载自增；UI 列表重建与黄点缓存失效信号） */
    /* §28 广播地区：region=RadioRegionId（0xFF=出厂默认宽表），regionVer=应用完成
     * 自增（设置页 toast/值列刷新驱动；原子槽 latest-wins 无反馈问题的完成信号） */
    uint8_t region;
    uint16_t regionVer;
    bool timeValid;     /* RDS CT 校时有效 */
    uint8_t hour;       /* 0~23 */
    uint8_t minute;     /* 0~59 */
};

/* ===== 生命周期 ===== */
void radio_init(void);   /* 建 I2C + radio 任务（幂等，main.cpp setup 调用） */
bool radio_ready(void);  /* 芯片探测完成（线程安全） */
bool radio_ssb_ready(void);  /* 当前芯片处于 patched 态（首次成功载入后 true；FM/powerDown 后含义见 Radio.cpp） */
bool radio_ssb_enabled(void); /* SSB 能力恒可用（patch 数据已嵌入固件；UI 菜单门用这个） */
void radio_cmd_ring_vol(int v); /* 响铃音量覆盖（闹钟方案 §2.2.3）：-1=撤销恢复 volmap 真源；0-31=覆盖 */

/* ===== 状态快照 ===== */
void radio_get_status(RadioStatus *out);
/* 有界等待读（2026-11-17 RC 卡死战役）：跨任务只读状态用——持锁者停摆时
 * portMAX_DELAY 会把调用方（RC 任务）永久钉死；超时返回 false 且 *out 不变。
 * UI 既有路径继续走 radio_get_status（portMAX_DELAY，语义不变）。 */
bool radio_get_status_t(RadioStatus *out, uint32_t timeoutMs);

/* ===== 页面生命周期 ===== */
uint32_t radio_cmd_page_enter(void);   /* 返回本次会话代际，UI 保存并在离页时回传 */
void radio_cmd_page_leave(uint32_t expectedPageGen); /* 代际不匹配直接丢弃 */

/* ===== 功放闸门（跨模块；docs/网络收音机方案.md 2.3 单一 owner） =====
 * 网络收音机播放期请求接管 PIN_AMP_EN（hold=true 拉高），false 交还页面逻辑
 * （非收音机页保持关闭）。不参与 pageGen 过滤；仅收音机页非活跃时动 GPIO。 */
void radio_cmd_amp_hold(bool hold);

/* 功放实态查询（docs/功放AB-D模式控制方案.md v2；互审 P1-3）：NetRadio 的
 * "等功放交还"轮询专用口——补脉冲期间 IO10 有 5μs 低电平，5ms 采样轮询有
 * ~0.1% 概率误判"已交还"→ 功放实际开着时翻 IO14/挂 IO3=爆音 flake。本口在
 * 脉冲期按"仍开"返回，替代 digitalRead(PIN_AMP_EN) 的轮询判据。 */
bool radio_amp_is_on(void);

/* ===== 功放 AB/D 模式补脉冲（docs/功放AB-D模式控制方案.md v2）=====
 * 生效模型=延后应用（互审 P0-1）：设置页只落 NVS+原子影子，补脉冲一律由
 * radioTask 在功放开启序列内、输入静音期、芯片解静音前执行（三挂点见方案 §4.3）。
 * 目标档读 disp_ampmode_rt()（无 NVS 访问），E5 定标常数决定 AB/D 各发几沿。 */
void radio_diag_amp_pulses(uint8_t n); /* a<N>：E5 定标（强制关断→开门→250ms→发 N 脉冲；
                                        * 直接驱 IO10 不过账本——诊断期收音机页须空闲） */

/* ===== cast 交接静音窗（音频推送终极形态方案 §6.1；跨任务计数式） =====
 * IO3 硬件静音（高=静音）的 CastSvc 交接专用窗：take 序列先挂（切源前静音）、
 * release 序列/2s 超时兜底收（「不管成败都关静音」）。与 radioTask 内部 extMute 窗
 * 电平取或并存，互不踩；泄漏防线=CastSvc 2s 兜底+radioTask 4s 守卫双闸。 */
void radio_extmute_hold(const char *tag);
void radio_extmute_release(const char *tag);
void radio_extmute_force_clear(const char *tag); /* 兜底/交错收口：残留计数一次清零 */
uint8_t radio_extmute_cast_cnt(void); /* 在挂计数（诊断视图） */
bool radio_extmute_mute_held(void);   /* 全项目 IO3 拉低统一谓词（内部窗||cast 窗） */

/* ===== 电源命令（跨模块；网络收音机互斥用） =====
 * on=false：SI4732 掉电（幂等；仅收音机页非活跃时执行）。复电不在此做——
 * 回收音机页由既有 PP_ENTER→ensurePowered() 路径自动恢复。 */
void radio_cmd_power(bool on);

/* ===== OTA 升级静音位（docs/OTA与心跳上报方案.md 附录 T，2026-10-26） =====
 * 升级窗可达分钟级，cast 计数窗的 2s/4s 泄漏守卫语义不适用——独立布尔位与
 * 内部窗/cast 窗电平取或，不受任何泄漏守卫与 force_clear 影响。 */
bool radio_ota_begin(void); /* 挂 IO3 静音位；页非活跃再发 SI4732 掉电。返回=true=已发起
                             * 下电（可等 radio_powered()==false）；false=收音机页活跃仅
                             * 静音（不下电——避免「死芯片 I2C」新暴露面，互审 P0-3 修订） */
void radio_ota_end(void);   /* 撤静音位（失败路径收口用）；已下电的 FM 不自动复电 */

/* ===== 后台播放（v2.16；docs/收音机交互方案v2.md §18；§30.2 记忆化）===== */
void radio_cmd_bg_play(bool bg); /* 开关后台：离页保持出声（偏好写 NVS radio/bgplay；重进页=恢复偏好） */
bool radio_bg_play_get(void);    /* 菜单值列（=偏好镜像，非运行位） */
bool radio_bg_running(void);     /* 主菜单「FM 后台」判据（标题栏方案 §C.5：运行位+上电位双判） */
bool radio_powered(void);        /* SI4732 上电位（§7.17 抢占判定用：FM 前台播=上电，无论 bg 位） */
bool radio_page_active(void);    /* 收音机页活跃位（远程控制方案 §5.3：radio_cmd_tune/seek 的
                                  * pageActive 硬门同源查询口——非页活跃直调会被静默吞，
                                  * 调用方据此决定直调/转执行器两段式） */

/* ===== 搜台算法双引擎（§36；docs/收音机交互方案v2.md） ===== */
uint8_t radio_seek_algo_get(void); /* 当前偏好（0=自研 1=官方；菜单值列=镜像口径） */
void radio_cmd_seek_algo(uint8_t algo); /* 切换偏好（生效点=下一次起扫闩锁；SSB 域起扫时
                                         * 被谓词强制自研 §36.2.7，切换仍允许） */

/* ===== 广播地区（§28；设置页入口，latest-wins 原子槽——不走命令队列，免
 * pageGen 丢弃门与芯片未就绪滞留门两静默窗口；离页/关机态照常消费） ===== */
void radio_region_request(uint8_t regionId); /* 应用地区（RG_DEF=0xFF 恢复默认；非法 id 忽略） */
uint8_t radio_region_get(void);              /* 当前地区（线程安全；设置页值列） */

/* ===== 爆音定位诊断（2026-11-04 互审 Phase2；串口 x 钩子驱动）=====
 * 全部默认 0/关=与 2.23.246 行为逐字节一致；仅诊断期由串口钩子改写。
 * x1/x2/x3 直写 GPIO/I2C 供单器件边沿听感定位——诊断时收音机页须空闲
 * （无扫描/无切换），与 radioTask 的 I2C 并发风险由使用纪律覆盖 */
void radio_diag_io3_toggle(void);      /* x1：IO3 单独翻转（静音电路自身边沿听感） */
void radio_diag_amp_toggle(void);      /* x2：IO10 单独翻转（功放使能自身 pop） */
void radio_diag_chipmute_toggle(void); /* x3：芯片软静音单独翻转（mute/unmute 自身 pop） */
void radio_diag_band(uint8_t band);    /* x4：直发波段切换（绕过轮盘 UI=排除渲染负载） */
extern volatile uint32_t radio_diagCutDelayMs;  /* x6：切声侧 chip mute→amp off 间延迟 ms */
extern volatile uint32_t radio_diagRelDelayMs;  /* x7：恢复侧 chip unmute→IO3 release 间延迟 ms */
extern volatile uint32_t radio_diagAmpSettleMs; /* x8：功放稳定窗运行期覆盖（0=常量 60ms） */
extern volatile uint8_t  radio_diagPendingGate; /* x9：轮盘槽非空不出声（刀间 5-20ms blip 正解候选） */
extern volatile uint8_t  radio_diagSuppressBand;/* xA：抑制波段落地（UI-only：排除切波段动作） */
bool radio_diag_wheel_pending(void);   /* x9 判据：轮盘槽是否有未消费请求 */

/* ===== 业务命令（全部非阻塞；内部校验 pageActive，离页后迟到调用被丢弃） ===== */
void radio_cmd_tune(uint8_t band, uint32_t freqKhz); /* band 须为当前波段 */
void radio_cmd_seek(bool up);          /* 普通搜台（不存台） */
void radio_cmd_seek_cancel(void);      /* 用户取消扫描（原子路径） */
void radio_cmd_autoscan(void);         /* 自动搜索存台：正向扫一圈，停台自动存列表 */
void radio_cmd_band(uint8_t band);     /* 切波段（恢复该波段记忆参数） */
void radio_cmd_wheel_band(uint8_t band); /* §17.19 B：轮盘落地专用 latest-wins 槽（快转只落最终值，不排队积压） */
void radio_cmd_mod(uint8_t mod);       /* 切调制模式 FM/AM/LSB/USB（SSB 未就绪时保持原值） */
void radio_cmd_volume(int v);          /* 0~31 全局音量（VolumeMap 真源；芯片侧映射 0~63） */
void radio_cmd_mute(bool mute);        /* userMuted */
void radio_cmd_step(uint16_t stepKhz); /* 须为当前波段可选步进之一 */
void radio_cmd_bw(uint8_t idx);        /* 当前调制模式带宽表 idx */
void radio_cmd_gain(uint8_t v);      /* 255=AGC 自动；0-域上限=手动指数（调指数即退出 AGC；自由值方案 §3.3） */
void radio_cmd_den(uint8_t db);      /* 降噪=软静音最大衰减 dB（0-31，0=关） */
void radio_cmd_squelch(uint8_t db);  /* 静噪=软静音 SNR 门限 dB（FM 0-15 / AM·SSB 0-63，0≈不触发） */
void radio_cmd_seek_thr(uint8_t kind, uint8_t val); /* 搜台阈值 kind 0=FM RSSI/1=FM SNR/2=AM RSSI/3=AM SNR（0-127；六项优化方案 §A） */
void radio_cmd_bfo(int hz);            /* SSB 拍频（±RADIO_BFO_MAX_HZ，限幅对齐 100Hz） */
void radio_cmd_stereo_mode(bool forceMono);
void radio_cmd_search_mode(uint8_t mode); /* SearchMode（UI 状态持久化，无芯片操作） */
void radio_cmd_preset_clear(void);     /* 全部删除当前波段电台列表 */
void radio_cmd_preset_load(int idx);   /* 1~60 */
void radio_cmd_preset_del(uint8_t band, uint8_t idx); /* §25：单台删除（1 基 idx；异步命令；FS 失败 RAM 不动） */
uint32_t radio_get_preset(uint8_t band, int idx); /* 读电台频率（0=空槽；线程安全） */
int radio_preset_find_by_freq(uint8_t band, uint32_t freqKhz); /* 批2：频率→槽号单锁反查（0=无） */
void radio_get_presets(uint8_t band, uint32_t out[RADIO_PRESET_N]); /* §25：整表批读（单次锁；黄点缓存用） */
bool radio_get_presets_t(uint8_t band, uint32_t out[RADIO_PRESET_N], uint32_t timeoutMs); /* 有界等待版（RC 用；见 radio_get_status_t 注释） */
const char *radio_get_preset_name(uint8_t band, int idx); /* 用户配置台名（""=未配置；门户方案 §B） */
void radio_cmd_preset_reload(uint8_t band);               /* 门户整表提交后刷新（docs/设备配置门户方案.md） */
void radio_cmd_preset_reload_all(void);                   /* RC 批量预置表全量替换后刷新（2026-11-15：radioTask 内
                                                           * 循环 0..18 逐波段 forceAdopt——单命令不撞 8 深队列，
                                                           * 逐波段连发会静默丢弃并被 savePend 补做回写污染） */
/* §29 F3：clearPend 补做已收敛 radioTask 单写者（原 wprov 轮询接口 radio_preset_pending_*
 * 退役删除）；savePend（§29 F4）同在 radioTask，无跨任务位图访问 */
bool radio_fmname_lookup(uint32_t freqKhz, char *out, size_t cap); /* FM 台名（文本导入表；""=未配置） */
bool radio_fmname_lookup_t(uint32_t freqKhz, char *out, size_t cap, uint32_t timeoutMs);
void radio_cmd_fm_reload(void);                            /* 文本导入后刷新 FM 台名表 */
/* 频率别名（独立 freqalias 表；显示链最高优先级；精确 kHz，不做 100k 取整）。
 * request_reload 只置原子代际，radioTask 在扫描/芯片未就绪等提前返回之前消费。 */
bool radio_freq_alias_lookup(uint32_t freqKhz, char *out, size_t cap);
bool radio_freq_alias_lookup_t(uint32_t freqKhz, char *out, size_t cap, uint32_t timeoutMs);
uint32_t radio_freq_alias_rev(void);
uint32_t radio_freq_alias_rev_t(uint32_t timeoutMs);
uint32_t radio_freq_alias_session(void);
uint32_t radio_freq_alias_session_t(uint32_t timeoutMs);
void radio_freq_alias_request_reload(void);
int radio_get_preset_count(uint8_t band);         /* 非空槽数（线程安全） */

/* ===== 信号曲线与 ETM 扫频（docs/信号曲线与ETM扫频方案.md）===== */
/* 曲线历史（环形 600 点=约 60s@100ms；page_enter 清零；返回拷贝点数，out[0] 最旧） */
uint16_t radio_get_sig_history(uint8_t *rssiOut, uint8_t *snrOut, uint16_t cap);
/* ===== 信号瀑布（扫频 RSSI 瀑布：每行=监控窗口一圈快扫；方案附录 D/E）=====
 * 监控窗口档位（附录 E）：以进页/切档时的当前频率为中心，W0~W4=25/50/100/200/全段点数，
 * 行时长≈点数×30ms；窗口越界截断到波段边界（radioWfWindow 纯函数）。
 * 发起后持续循环扫圈（全程静音），行环每圈 commit 一行；切档=radioTask 内**原地换窗**
 * （互审 P0-2：不取消不重启，零音频扰动）；退出走 radio_cmd_seek_cancel（seekFinish
 * 唯一出口恢复出声）。帧常量：列=窗口网格（区间填充降采样），行 0=最新。 */
#define RADIO_WF_COLS 304
#define RADIO_WF_ROWS 120
#define RADIO_WF_SPAN_N 4                      /* W0~W3 档位数（附录 F：全段档已删，职责归 ETM） */
extern const uint16_t RADIO_WF_SPANS[RADIO_WF_SPAN_N]; /* {10,20,50,100}（数倍频宽口径） */
void radio_cmd_waterfall(uint8_t spanIdx);     /* 发起（首次）/切档（原地换窗，含选频态恢复扫描） */
/* 选频模式（附录 F.3）：dir=0,steps=0=进入（暂停扫频+tune 窗口中心+出声）；
 * dir=±1=移动 steps 格（窗口网格内夹紧+tune 出声）；恢复扫描=切档路径 */
void radio_cmd_wf_sel(int dir, int steps);
uint8_t radio_wf_ready(void);                  /* 瀑布缓冲可用（PSRAM 分配成功） */
uint8_t radio_wf_paused(void);                 /* 选频暂停态（UI 单源；附录 F P2-7） */
int radio_wf_get_frame(uint8_t *out);          /* 整帧拷贝（容量 COLS*ROWS；返回已积累行数） */
uint16_t radio_wf_row_ms(void);                /* 最近一行实际耗时（UI 标注「x.x s/行」） */
/* 实际监控窗口导出（s_statusMutex 保护；未发起时 lo=hi=0 供 UI 占位） */
void radio_wf_window(uint32_t *loKhz, uint32_t *hiKhz, uint32_t *centerKhz);

/* ===== ETM 扫频（恢复；docs/ETM扫频恢复方案.md §4.1）=====
 * 一键对当前波段静默快扫一圈（波段头→尾，fromLo 同 autoscan），产出独立临时
 * 电台列表（≤256 条，不占预置台位、不持久化；换波段/切模式/换地区/重启失效）。
 * 判定=恒自研逐点（radioSeekStopOk+两段式复测+段合并 FM≤100k≥2 点/其余 1 点），
 * 不走官方芯片 SEEK（无法逐点取样）。发起=接管式：在途扫描（瀑布/seek/autoscan）
 * 被静音罩住收编后立即起扫（互审 P1-1 a 案，无等待链）。 */
void radio_cmd_etm_scan(void);   /* 发起（拦截门在 etmStart；UI 侧另有 ready/powered 双门） */
void radio_cmd_etm_clear(void);  /* 清结果表（结果页「清空」操作项） */
uint8_t radio_etm_state(void);   /* 0=idle 1=scanning 2=done 3=failed（atomic 读；
                                  * UI 完成判定只认==2，不认 seekCompleted） */
int radio_etm_count(void);       /* 结果条数（锁内读；进度层台数与结果页同源） */
uint8_t radio_etm_band(void);    /* 结果所属波段（结果页顶行显示/按压直达用；无结果 0xFF） */
uint16_t radio_etm_step(void);   /* 结果/曲线所属步进（etmStart 快照；ETM 读侧映射专用——
                                  * 结果态改步进只影响下一轮扫描，旧网格不错位；0=从未扫过） */
int radio_etm_get(RadioEtmHit *out, int cap); /* 整表拷贝（锁内 memcpy；min(cap,count)，
                                  * out=NULL 返回 0）；UI 读侧缓冲文件级 static */
bool radio_etm_ready(void);      /* 瀑布退出后立即进 ETM 等场景的可用判据（state!=scanning） */
int radio_etm_curve(uint8_t *out, int cap); /* 扫频 RSSI 波形缓冲整拷（ETM 波形图数据源）：
                                  * out[idx]=该网格点 RSSI（0-127），已扫点数=count，
                                  * 返回 count=min(count,cap)；out=NULL 返回 0。
                                  * 缓冲 PSRAM 一次分配常驻（2026-10-28 用户定案），
                                  * etmStart 清零，seekStep 每点写（s_statusMutex 保护） */
