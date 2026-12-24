"""native 测试环境注入 MinGW gcc 路径（toolchain-gccmingw32 由 `pio pkg install -g -t toolchain-gccmingw32` 安装）"""
import os

Import("env")

gcc_dir = os.path.join(
    os.path.expanduser("~"), ".platformio", "packages", "toolchain-gccmingw32", "bin"
)
if os.path.isdir(gcc_dir):
    env.PrependENVPath("PATH", gcc_dir)
