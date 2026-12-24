/* 生成物：tools/gen_menu_icons.py（勿手改）——主菜单彩色图标 f3d 套件表 */
#include "lvgl.h"

extern const lv_image_dsc_t mmi_f3d_weather;
extern const lv_image_dsc_t mmi_f3d_radio;
extern const lv_image_dsc_t mmi_f3d_netradio;
extern const lv_image_dsc_t mmi_f3d_settings;
extern const lv_image_dsc_t mmi_f3d_about;

extern const lv_image_dsc_t mmi_f3d_clock;
extern const lv_image_dsc_t mmi_f3d_airplay;
extern const lv_image_dsc_t mmi_f3d_heart;
extern const lv_image_dsc_t mmi_f3d_books; /* v2-29：定阅播放书本图标（Fluent 3D books） */
/* 音频推送终极形态（方案 §5.1）：AirPlay/DLNA 两卡合并「音频推送」沿用 airplay 件，
 * dlna 件退役（9→8；mmi_f3d_dlna.c 文件保留不引用，flash 由链接器裁剪——
 * 数组缩容必须与 MainMenu ITEM_N 同步，a91d916 越界读先例）
 * v2-29（2026-11-01 用户定案）：定阅播放移到「音频推送」后/「设置」前（数据行 6），
 * 设置顺移行 7；图标=书本（原齿轮占位与设置重复） */
const lv_image_dsc_t *const mmi_set_f3d[9] = {&mmi_f3d_heart, &mmi_f3d_weather, &mmi_f3d_clock, &mmi_f3d_radio, &mmi_f3d_netradio, &mmi_f3d_airplay, &mmi_f3d_books, &mmi_f3d_settings, &mmi_f3d_about};
