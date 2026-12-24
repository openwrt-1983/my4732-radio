cmake_minimum_required(VERSION 3.16)

# MyRadio: 官方 libs 构建工程（2026-11-16）
# 纯 IDF CMake 构建 arduino 组件（无 pioarduino hybrid 干扰），sdkconfig 开
# TLS1.3+PSA，产出 framework-arduinoespressif32-libs/esp32s3 布局的库。
# managed 组件由 arduino 的 idf_component.yml 经组件管理器自动拉取。
# unity/cmock=测试组件；fb_gfx=老组件类型冲突——排除。
set(EXCLUDE_COMPONENTS unity cmock fb_gfx)
# IDF 6.0 新增结构体字段触发老组件 -Werror=missing-field-initializers——豁免
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wno-error=missing-field-initializers -Wno-error=deprecated-declarations")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wno-error=missing-field-initializers -Wno-error=deprecated-declarations")
set(EXTRA_COMPONENT_DIRS
    "${CMAKE_CURRENT_LIST_DIR}/../components/arduino"
)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(myradio_arduino_libs)
