# MyRadio mbedtls TLS1.3 重编最小 IDF 工程（2026-11-16）
# 目的：用 libs 包同款 sdkconfig（esp32s3 全量配置）+ 开启 TLS1.3/PSA，
# 重编 libmbedtls/libmbedcrypto/libmbedx509 三库，替换 arduino-libs 预编译件。
# 用法：python tools/mbedtls_build/build.py
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(myradio_mbedtls)
