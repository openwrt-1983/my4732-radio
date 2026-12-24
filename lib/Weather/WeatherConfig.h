/**
 * @file WeatherConfig.h
 * @brief 天气数据源编译期配置（tools/gen_net_config.py 自动生成——勿手改）
 *
 * 来源：tools/MINI4732-config.txt 的 weatherurl/weathertype/ntphost 行；
 * 改接口地址/城市/供应商：改 txt 后重跑生成器并重编（方案 §2.1，v2 设置页时改 NVS 覆盖）。
 * 默认 itboy=中国天气网镜像（纯 HTTP 无 key），廊坊城市码 101090601。
 */
#pragma once

#define WEATHER_URL "http://t.weather.itboy.net/api/weather/city/101090601"
#define WEATHER_PROVIDER_ITBOY
#define WEATHER_NTP_HOST "ntp.aliyun.com"
