/**
 * @file weather_icons.c
 * @brief 天气图标查表实现（说明见 weather_icons.h；符号由 icons/*.c 定义）
 */
#include "weather_icons.h"

/* icons/ 下 32 个生成物（wx_<尺寸>_<名>.c）*/
#define D(name) LV_IMG_DECLARE(wx_44_##name); LV_IMG_DECLARE(wx_16_##name);
D(clear_day)
D(clear_night)
D(partly_cloudy_day)
D(partly_cloudy_night)
D(cloudy)
D(rain)
D(extreme_rain)
D(thunderstorms)
D(snow)
D(extreme_snow)
D(sleet)
D(fog)
D(mist)
D(haze)
D(dust)
D(not_available)
#undef D

static const lv_image_dsc_t *const S_44[WICON_N] = {
    &wx_44_clear_day, &wx_44_clear_night, &wx_44_partly_cloudy_day, &wx_44_partly_cloudy_night,
    &wx_44_cloudy,    &wx_44_rain,        &wx_44_extreme_rain,      &wx_44_thunderstorms,
    &wx_44_snow,      &wx_44_extreme_snow, &wx_44_sleet,            &wx_44_fog,
    &wx_44_mist,      &wx_44_haze,        &wx_44_dust,              &wx_44_not_available,
};

static const lv_image_dsc_t *const S_16[WICON_N] = {
    &wx_16_clear_day, &wx_16_clear_night, &wx_16_partly_cloudy_day, &wx_16_partly_cloudy_night,
    &wx_16_cloudy,    &wx_16_rain,        &wx_16_extreme_rain,      &wx_16_thunderstorms,
    &wx_16_snow,      &wx_16_extreme_snow, &wx_16_sleet,            &wx_16_fog,
    &wx_16_mist,      &wx_16_haze,        &wx_16_dust,              &wx_16_not_available,
};

const lv_image_dsc_t *weather_icon_44(uint8_t code)
{
    if ((unsigned)code >= WICON_N)
        return &wx_44_not_available;
    return S_44[code];
}

const lv_image_dsc_t *weather_icon_16(uint8_t code)
{
    if ((unsigned)code >= WICON_N)
        return &wx_16_not_available;
    return S_16[code];
}
