/**
 * @file win_main.cpp
 * @brief 收音机 LVGL 脱机模拟器（Win32 可交互窗口）：真实 LVGL 渲染管线 + 键盘操作
 *
 * 操作（键盘=拨轮手势映射，交互方案 v2）：
 *   → / ←          ：拨轮顺/逆时针一格（按搜索模式动作；菜单/轮盘/调整态=移动）
 *   Shift+→ / ←   ：按住旋转 HOLD_UP / HOLD_DOWN（音量 ±，白底居中弹窗）
 *   回车/空格      ：短按（切搜索模式/菜单确认/轮盘切换/取消扫描）
 *   L              ：长按（全功能菜单开关）
 *   D              ：双击（波段轮盘开关）
 *   ↑ / ↓          ：BOOT/POWER 物理键音量 ±（按住连发）
 * 启动链：开窗即播启动动画（真机同链 bootPage→菜单），空格按压可跳过；
 *   命令行 `sim_ui_v2.exe firstboot` = 真机 needProv 判定（凭据空→配网页）。
 * 窗口 640×340（2 倍缩放显示 320×170 画面）。
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "UiTheme.h"
#include <stdlib.h>
#include <lvgl.h>
#include <stdio.h>
#include <string.h>
#include "AppUI.h"
#include "RadioUI.h"
#include "NetRadioUI.h"
#include "WifiProvUI.h"
#include "SettingsUI.h"
#include "WeatherUI.h"
#include "BootAnim.h"
#include "MainMenu.h"
#include "menu_icons.h" /* 彩色图标套件表（sim/menu_icons 生成物，审核用） */
#include "HwKeys.h"    /* KeyGesture 枚举（F1-F4 按键注入） */
#include "WifiCreds.h" /* wifiStoreCount/SkipGet：首启判定（真机 src/main.cpp:782 同款） */
#include "Brightness.h" /* disp_bootpage：开机默认装配镜像读值（假体在 radio_stub） */
#include "Radio.h"
#include "DialEncoder.h"

static uint16_t s_frame[320 * 170]; /* RGB565 帧缓冲（flush_cb 写入） */
static BITMAPINFOHEADER s_bmi;
static DWORD s_masks[3] = {0xF800, 0x07E0, 0x001F}; /* 565 掩码（必须紧跟 header，否则 StretchDIBits 失败=全空白） */
static BITMAPINFO *s_bmiFull = NULL;
static HWND g_hwnd = NULL;
static HDC g_memdc = NULL;

/* ---- 按键注入（sim/main.cpp 提供 uiSimSetKeys；BOOT 音量键已下线） ---- */

/* ---- LVGL ---- */
static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    (void)disp;
    lv_coord_t w = area->x2 - area->x1 + 1;
    lv_coord_t h = area->y2 - area->y1 + 1;
    for (lv_coord_t y = 0; y < h; y++)
        for (lv_coord_t x = 0; x < w; x++)
        {
            const uint8_t *p = px_map + ((y * w + x) * 2);
            int dx = area->x1 + x, dy = area->y1 + y;
            if (dx >= 0 && dx < 320 && dy >= 0 && dy < 170)
                s_frame[dy * 320 + dx] = (uint16_t)(p[0] | (p[1] << 8));
        }
    lv_display_flush_ready(disp);
}

static uint32_t tick_cb(void) { return GetTickCount(); }

/* 装配：真机启动链（bootPage 第一屏 → 2400ms 闹钟/按压跳过 → home）。
 * 日常态 home=菜单（模拟已配网真机）；命令行带 firstboot 时走真机 needProv 判定
 * （sim 凭据仓默认空 → 配网页），docs/WiFi配网方案.md §8.4 */
static void lvgl_setup(bool firstboot)
{
    lv_init();
    lv_tick_set_cb(tick_cb);
    lv_display_t *disp = lv_display_create(UI_RES_W, UI_RES_H);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(disp, flush_cb);
    static uint8_t buf1[320 * 40 * 2];
    lv_display_set_buffers(disp, buf1, NULL, sizeof(buf1), LV_DISPLAY_RENDER_MODE_PARTIAL);

    radio_init();
    hwKeysBegin(); /* 绑定表播种（全槽=未覆盖）——缺失则键4 重映射把静态零表当
                    * 「用户绑成无操作」，单击/长按/双击全被吞（2026-10-26 用户反馈
                    * 「键盘链条断了」根因；拨轮旋转直通不受影响所以假半活）。
                    * sim/main.cpp:1831 与真机 src/main.cpp:1475 均有调用，win 壳漏了 */
    const AppPage *home = &menuPage;
    if (firstboot && wifiStoreCount() == 0 && !wifiStoreSkipGet())
        home = &wifiProvPage;
    wifiProvUI_setExitPage(&menuPage);  /* 配网页退出→菜单（真机装配同款） */
    wifiProvUI_setOkPage(&weatherPage); /* 配网成功→日历天气页（v3.1） */
    /* 开机默认页装配镜像（docs/开机默认方案.md §6；门控/映射同 src/main.cpp setup 装配段） */
    if (home == &menuPage)
    {
        const AppPage *bootDest = NULL;
        switch (disp_bootpage())
        {
        case 1: bootDest = &weatherPage; break;
        case 2: bootDest = &radioPage; break;
        case 3: bootDest = &netRadioPage; break;
        default: break; /* 0=主菜单 / 脏值：不设出口 */
        }
        if (bootDest)
            bootanim_set_exit_page(bootDest);
    }
    app_ui_set_home(home);
    app_ui_init(&bootPage);
}

/* ---- 绘制：s_frame(565) → 窗口 2 倍缩放 ---- */
static void blit(HDC hdc)
{
    /* HALFTONE：窗口被手动拉伸到非整数倍时细条（绿条 4px 等）不丢行（2026-11-05） */
    SetStretchBltMode(hdc, HALFTONE);
    SetBrushOrgEx(hdc, 0, 0, NULL);
    StretchDIBits(hdc, 0, 0, 640, 340, 0, 0, 320, 170,
                  s_frame, s_bmiFull, DIB_RGB_COLORS, SRCCOPY);
}

extern "C" void uiSimTickRadio(void); /* v2.6 模拟 radio 任务拍进（同 sim/main.cpp） */
extern "C" void uiSimSetProvScene(int kind); /* WiFi 配网假体场景注入（wifi_prov_stub，同 sim/main.cpp） */

/* ---- 物理键状态注入（每帧根据 ↑/↓ 虚拟键更新：↑=键2、↓=键3——
 *      与真机"上/下那一对"同号（2026-10-29 引脚终审后对齐）；键1 无模拟键 ----
 * 键状态直驱 HwKeys 手势状态机（真机 2ms esp_timer 链；sim 按帧喂电平+虚拟时钟）。 */
static uint16_t s_keyMask = 0;
static uint32_t s_keyTick = 1000;
extern "C" void uiSimSetKeys(uint16_t mask) { s_keyMask = mask; }
static void updateButtons(void)
{
    bool up = (GetAsyncKeyState(VK_UP) & 0x8000) != 0;
    bool dn = (GetAsyncKeyState(VK_DOWN) & 0x8000) != 0;
    s_keyMask = (uint16_t)((up ? 0x02u : 0u) | (dn ? 0x04u : 0u)); /* bit1=键2 bit2=键3 */
    hwKeysFeedRaw(s_keyTick, s_keyMask);
    s_keyTick += 16; /* sim 帧≈16ms（与 sim/main.cpp 的 sim_tick 同源） */
}

/* 图标套件热键：切走后跨帧回主菜单（AppUI 切换节流 100ms，同帧连发第二发会被丢弃；
 * menu_set_icons 在页面创建时读取，重建菜单页才生效） */
static void reapply_home_cb(lv_timer_t *t)
{
    (void)t;
    app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
}

/* 响度弹窗热键（'U'，响度对齐方案 §6）：进设置页后延迟注入等效操作链
 * （旋 3 格聚焦「响度设置」行 + 短按开弹窗；延迟防切页动画期事件被吞） */
static void loud_popup_cb(lv_timer_t *t)
{
    (void)t;
    for (int i = 0; i < 3; i++) app_ui_handle_event(DIAL_UP, 1);
    app_ui_handle_event(DIAL_CLICK, 0);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_KEYDOWN:
        switch (wp)
        {
        case VK_RIGHT:
            if (GetAsyncKeyState(VK_SHIFT) & 0x8000)
                app_ui_handle_event(DIAL_HOLD_UP, 1); /* 按住向下拨=音量+ */
            else
                app_ui_handle_event(DIAL_UP, 1);
            break;
        case VK_LEFT:
            if (GetAsyncKeyState(VK_SHIFT) & 0x8000)
                app_ui_handle_event(DIAL_HOLD_DOWN, 1); /* 按住向上拨=音量− */
            else
                app_ui_handle_event(DIAL_DOWN, -1);
            break;
        case VK_RETURN:
        case VK_SPACE: app_ui_handle_event(DIAL_CLICK, 0); break;
        case 'L': app_ui_handle_event(DIAL_LONG_PRESS, 0); break;
        case 'N': app_ui_go(&netRadioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); break;
        case 'M': app_ui_go(&radioPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); break;
        case 'P': uiSimSetProvScene(4); /* 2026-10-31：演示已联网进入=④ 局域网配置入口行（未联网首配观感见 build_sim 场景 prov） */
                 app_ui_go(&wifiProvPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); break; /* WiFi 配网页 */
        case 'S': app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); break; /* 设置页（一级） */
        case 'W': app_ui_go(&wifiSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); break; /* Wi-Fi 设置页（二级） */
        case 'B': app_ui_go(&lightSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); break; /* 亮度设置页（v3） */
        case 'T': app_ui_go(&sleepSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); break; /* 休眠设置页（v3） */
        case 'A': app_ui_go(&aboutPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); break; /* 关于本机页（v3） */
        case 'E': app_ui_go(&weatherPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); break; /* 日历天气页（weather_stub 场景 0） */
        case 'O': app_ui_go(&otaSettingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250); break; /* 固件升级页（ota_stub 场景 0） */
        case 'H': app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250); break; /* 回主菜单（=真机 go_home） */
        case 'K': /* UI 皮肤循环（2026-10-26 九肤：0=玄金 1=沧青 2=鎏金 3=iPod银 4=墨玉 5=缥青 6=宣纸 7=琥珀夜 8=荧翠夜；回主页重建后各页即新肤） */
            uiSkinSet((uint8_t)((uiSkinGet() + 1) % 9));
            fprintf(stderr, "[sim] skin -> %d (%s)\n", (int)uiSkinGet(),
                    uiSkinGet() == 3 ? "ipod" : uiSkinGet() == 2 ? "amber" : uiSkinGet() == 1 ? "cyan" : "gold");
            app_ui_go_home(LV_SCR_LOAD_ANIM_FADE_IN, 250);
            break;
        case 'U': /* 设置页→响度弹窗（响度对齐方案 §6 交互走查） */
            app_ui_go(&settingsPage, LV_SCR_LOAD_ANIM_FADE_IN, 250);
            {
                lv_timer_t *lt = lv_timer_create(loud_popup_cb, 300, NULL);
                lv_timer_set_repeat_count(lt, 1);
            }
            break;
        case '1': /* 图标套件切换（回主菜单查看）：1=字体符号 2=Fluent3D 3=Twemoji 4=OpenMoji */
        case '2':
        case '3':
        case '4':
        {
            const lv_image_dsc_t *const *set = NULL;
            if (wp == '2') set = mmi_set_f3d;
            else if (wp == '3') set = mmi_set_tw;
            else if (wp == '4') set = mmi_set_om;
            menu_set_icons(set);
            app_ui_go(&netRadioPage, LV_SCR_LOAD_ANIM_NONE, 0); /* 离开菜单（同页守卫允许重复进入他页） */
            lv_timer_t *t = lv_timer_create(reapply_home_cb, 150, NULL);
            lv_timer_set_repeat_count(t, 1);
            break;
        }
case 'X': /* §17.22 演练开关：模拟轮盘门拦——双击改走兜底列表（再按还原；状态见控制台 [sim] wheel blocked） */
        {
            extern void uiSimSetWheelBlocked(int on);
            static int s_blked = 0;
            s_blked = !s_blked;
            uiSimSetWheelBlocked(s_blked);
            break;
        }
                case 'D': app_ui_handle_event(DIAL_DOUBLE_CLICK, 0); break;
        case VK_F1: /* 四物理按键注入（物理按键与收藏方案 §7.4；数字键 1-4 已被图标切换占用）：
                     * F1..F4=键1..4 单击 / Shift+F*=长按 / Ctrl+F*=双击 */
        case VK_F2:
        case VK_F3:
        case VK_F4:
        {
            uint8_t key = (uint8_t)(wp - VK_F1 + 1);
            uint8_t ges = (uint8_t)KG_CLICK;
            if (GetAsyncKeyState(VK_SHIFT) & 0x8000) ges = (uint8_t)KG_LONG;
            else if (GetAsyncKeyState(VK_CONTROL) & 0x8000) ges = (uint8_t)KG_DOUBLE;
            app_ui_handle_key(key, ges);
            break;
        }
        case 'V': /* 网收播放页（改绑方案 §2.1：菜单「界面」；自由值方案 §5.2 MI_UI 7→6；菜单排序方案 v1.1 §U7 MI_UI 再 6→4：长按→旋 4 格→短按） */
            app_ui_handle_event(DIAL_LONG_PRESS, 0);
            for (int i = 0; i < 4; i++) app_ui_handle_event(DIAL_UP, 1);
            app_ui_handle_event(DIAL_CLICK, 0);
            break;
        }
        return 0;
    case WM_PAINT:
    {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        blit(hdc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR lpCmdLine, int nCmdShow)
{
    WNDCLASSA wc = {};
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.lpszClassName = "RadioSim";
    RegisterClassA(&wc);

    g_hwnd = CreateWindowA("RadioSim", "My4732Radio 模拟器 (→←旋转 空格=单击/跳过开机动画 D双击 L长按 "
                           "N网收 M收音机 E天气 P配网 S设置 W WiFi B亮度 T休眠 A关于 O固件 H主菜单 "
                           "Shift+→←音量)",
                           WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                           CW_USEDEFAULT, CW_USEDEFAULT, 656, 388,
                           NULL, NULL, hInst, NULL);

    /* DIB：320×170 RGB565（BITFIELDS 掩码必须随 BITMAPINFO 一起传给 StretchDIBits） */
    s_bmiFull = (BITMAPINFO *)malloc(sizeof(BITMAPINFOHEADER) + sizeof(s_masks));
    memset(s_bmiFull, 0, sizeof(BITMAPINFOHEADER) + sizeof(s_masks));
    s_bmi = (BITMAPINFOHEADER){};
    s_bmi.biSize = sizeof(BITMAPINFOHEADER);
    s_bmi.biWidth = 320;
    s_bmi.biHeight = -170; /* top-down */
    s_bmi.biPlanes = 1;
    s_bmi.biBitCount = 16;
    s_bmi.biCompression = BI_BITFIELDS;
    s_bmiFull->bmiHeader = s_bmi;
    memcpy(s_bmiFull->bmiColors, s_masks, sizeof(s_masks));

    ShowWindow(g_hwnd, nCmdShow);
    SetForegroundWindow(g_hwnd);
    SetFocus(g_hwnd);

    lvgl_setup(strstr(lpCmdLine, "firstboot") != NULL);

    HDC wdc = GetDC(g_hwnd);
    MSG msg;
    for (;;)
    {
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE))
        {
            if (msg.message == WM_QUIT) goto done;
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        updateButtons();
        uiSimTickRadio(); /* stub 异步拍推进（seek 延迟 2 拍等）——缺失致 AUTO 模式旋转=触发搜台但永不启动、界面零反应 */
        lv_timer_handler();
        blit(wdc); /* 常规帧直接 blit（省 WM_PAINT 往返） */
        ValidateRect(g_hwnd, NULL);
        Sleep(5);
    }
done:
    ReleaseDC(g_hwnd, wdc);
    return 0;
}
