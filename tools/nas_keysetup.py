#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""NAS SSH 密钥一次性注入器（docs/OTA与心跳上报方案.md 附录 M.2）

用法（交互，人工运行）：python tools/nas_keysetup.py
  密码经 getpass 交互输入（不回显、不进 argv/env/shell 历史、不落盘）。
注入成功后 tools/nas_deploy.py 全部走密钥认证，密码不再出现。

运行环境：C:/.platformio/penv/Scripts/python.exe（paramiko 所在解释器）。
本脚本不含任何凭证。
"""
import getpass
import os
import sys

import paramiko

HOST = "192.168.30.100"
PORT = 2222
USER = "autopush"
PUBKEY = os.path.expanduser("~/.ssh/id_ed25519.pub")


def main():
    if not os.path.isfile(PUBKEY):
        print("[key] 缺公钥 %s，先：ssh-keygen -t ed25519 -N '' -f ~/.ssh/id_ed25519" % PUBKEY)
        sys.exit(1)
    pub = open(PUBKEY, encoding="utf-8").read().strip()

    pw = getpass.getpass("NAS password: ")  # 仅进程内存（方案 M.2）
    cli = paramiko.SSHClient()
    cli.load_system_host_keys()
    cli.set_missing_host_key_policy(paramiko.RejectPolicy())  # 首连需先 ssh-keyscan，见下
    try:
        cli.connect(HOST, port=PORT, username=USER, password=pw, timeout=10)
    except paramiko.ssh_exception.SSHException as e:
        if "not found in known_hosts" in str(e) or "Server not found" in str(e):
            print("[key] 主机键未登记，先执行（指纹核对后）：")
            print("  ssh-keyscan -p %d %s >> ~/.ssh/known_hosts" % (PORT, HOST))
            sys.exit(2)
        raise
    # 家目录探测（互审 P1-6：DSM 可能未启用用户家目录）
    _, out, _ = cli.exec_command("echo HOME=$HOME; test -w $HOME && echo WRITABLE || echo RO", timeout=10)
    lines = out.read().decode().split()
    home = lines[0].split("=", 1)[-1] if lines else ""
    writable = "WRITABLE" in lines
    print("[key] HOME=%s writable=%s" % (home, writable))
    if not home or not writable:
        print("[key] 家目录不可用：DSM 控制面板→用户与群组→高级→启用家目录服务后重试")
        cli.close()
        sys.exit(3)

    cmd = (
        'mkdir -p $HOME/.ssh && chmod 700 $HOME/.ssh && touch $HOME/.ssh/authorized_keys && '
        'chmod 600 $HOME/.ssh/authorized_keys && '
        'grep -qF "%s" $HOME/.ssh/authorized_keys || echo "%s" >> $HOME/.ssh/authorized_keys'
    ) % (pub.split()[1][:20], pub)
    _, out, err = cli.exec_command(cmd, timeout=10)
    e = err.read().decode().strip()
    cli.close()
    if e:
        print("[key] 注入出错:", e)
        sys.exit(4)
    print("[key] 公钥已注入，验证：nas_deploy.py --probe（应免密连接）")


if __name__ == "__main__":
    main()
