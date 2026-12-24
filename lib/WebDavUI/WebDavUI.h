/* WebDavUI.h — 「定阅播放」页面（WebDAV NAS 浏览+队列连播）
 *
 * docs/WebDAV订阅播放方案.md M4。交互（用户定案）：
 *   主菜单「定阅播放」→ 一级目录（分类）→ 二级文件列表 → 点文件=队列连播（从选中项
 *   顺序播到底）。播放走 netradio_cmd_play_ext_ex(TAG_WEBDAV)（ext 通道，§3.1-ii）；
 *   连播终态驱动（§3.1-iii 四态机）；离页即停播+持网释放（§3.2-4，LV_EVENT_DELETE
 *   无条件 netradio_cmd_stop）。
 *
 * 线程模型：LVGL（UI）+ worker 任务（PROPFIND/连播，静态栈 6KB core0 prio1，按需
 * 创建+空闲 30s 自灭）；worker 不碰 LVGL，经 volatile 快照+lv_timer 上下文刷新。
 */
#pragma once
#include "../AppUI/AppUI.h"
#include "../WebDav/WebDav.h" /* WDAV_NAME_CAP（WdRcEntry 名上限；设备/sim/native 三形态同源） */
#include <stdint.h>
#include <stddef.h>

extern const AppPage webdavPage;

/* 播放覆盖层皮肤（0=m1 银白 1=m2 霓虹现代 2=m3 频谱 3=m4 黑胶 4=m5 磁带 5=m6 杂志；
 * docs/播放界面六皮肤方案.md；sim 场景注入用，设置项+NVS 在定稿批接入） */
void webdavui_set_play_skin(uint8_t skin);
uint8_t webdavui_get_play_skin(void);

/* 配置写入（NVS webdav/{url,user,pwd}；门户「订阅播放」段挂账期的
 * 串口 'W' 钩子与未来门户段共用入口） */
void webdavui_cfg_set(const char *url, const char *user, const char *pwd, const char *dir);
void webdavui_cfg_get(char *url, size_t urlCap, char *user, size_t userCap,
                      char *dir, size_t dirCap, bool *pwdSet, bool *has);
bool webdavui_cfg_ready(void);

#ifdef SIM_BUILD
/* sim 场景专用：强制加载中态（转圈动画视觉验收；真机构建不编译） */
void webdavui_sim_busy(int on);
#endif

/* ===== RC 远控桥（docs/远程控制WebDAV页签方案.md §6.1/§8；2026-11-14）=====
 * 第三并发方（rcTask HTTP）接入浏览状态机：互斥 s_rcMu 收口共享态，
 * 浏览代数 gen 单向自增做页面刷新判据。详见方案 §8 互斥协议。 */

/* RC 页条目拷贝体（互斥内批量拷出；name=解码显示名，与设备列表同源） */
typedef struct WdRcEntry
{
    char name[WDAV_NAME_CAP];
    uint32_t size;
    uint8_t isDir;
} WdRcEntry;

/* 浏览态快照（rcTask 侧读；gen/busy/fail 与 ls 响应同账，status wd 块同源） */
typedef struct WdRcSnap
{
    uint32_t gen;  /* 浏览代数（worker 每次加载完成 +1，含失败） */
    uint8_t busy;  /* PROPFIND 在途（条目数组正被重建，读侧必须让路） */
    int failRc;    /* 上次加载失败码（0=无） */
    int total;     /* 当前条目数（busy 期为旧值，读侧以 busy 为准不给 list） */
    int cur;       /* 连播当前项 idx（-1=队未激活；放松原子，显示性） */
    uint8_t st;    /* worker 三态机：0=IDLE 1=PENDING 2=PLAYING */
    char dirName[WDAV_NAME_CAP]; /* 当前目录末段显示名（s_curDir 已解码，直接取末段；根=空串） */
} WdRcSnap;

/* 静态互斥创建（幂等；rcSetDesired 预热 + 各入口懒创建双保险；零堆） */
void webdavui_rc_init(void);

/* rcTask 侧（HTTP 上下文）读 */
void webdavui_rc_snapshot(WdRcSnap *out);
/* 批量拷贝 [off, off+max) 条目（互斥内）；返回实际条数（越界=0）。
 * 调用方约束：先 snapshot 确认 !busy（busy 期条目正被 worker 重建，拷出无意义）。 */
int webdavui_rc_entries_copy(int off, int max, WdRcEntry *out);

/* LVGL 侧（RC 执行器上下文）写；false=stale/越界（静默拒，页面 gen 轮询自愈） */
bool webdavui_rc_nav_apply(int a); /* -1=up -2=root -3=reload ≥0=进入第 idx 项（须目录） */
bool webdavui_rc_dispatch_play(int idx, uint32_t gen); /* gen 严格校验；页开=play_from，页未开=挂待播 */
void webdavui_rc_clear_autoplay(void); /* execFail 回滚/davDeleteCb 离页作废 */
