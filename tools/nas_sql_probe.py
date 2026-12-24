#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""NAS node/better-sqlite3 可行性实测（一次性）"""
import paramiko
import os

cli = paramiko.SSHClient()
cli.load_system_host_keys()
k = paramiko.Ed25519Key.from_private_key_file(os.path.expanduser("~/.ssh/id_ed25519"))
cli.connect("192.168.30.100", port=2222, username="autopush", pkey=k, timeout=15,
            allow_agent=False, look_for_keys=False)


def run(cmd, t=240):
    _, o, e = cli.exec_command(cmd, timeout=t)
    return (o.read().decode("utf-8", "replace") + e.read().decode("utf-8", "replace")).strip()


print("[CPU 架构]")
print(run("uname -m"))
print("[npm 版本]")
print(run("export PATH=/usr/local/bin:$PATH && npm -v 2>&1 | head -1"))
print("[better-sqlite3 安装实测(限时 3 分钟)]")
print(run("export PATH=/usr/local/bin:$PATH && rm -rf /tmp/sqlprobe && mkdir -p /tmp/sqlprobe && cd /tmp/sqlprobe && "
          "npm init -y >/dev/null 2>&1 && timeout 170 npm install better-sqlite3 --no-audit --no-fund 2>&1 | tail -4"))
# JS 测试代码走 exec 通道写文件（NAS SFTP 禁用），base64 避引号地狱
import base64
js = ("const D=require('better-sqlite3');"
      "const d=new D(':memory:');"
      "d.exec('CREATE TABLE t(a)');"
      "d.prepare('INSERT INTO t VALUES(?)').run(42);"
      "console.log('SQLITE_OK', d.prepare('SELECT a FROM t').get().a);")
b64 = base64.b64encode(js.encode()).decode()
print("[装完实测读写]")
print(run("cd /tmp/sqlprobe && echo %s | base64 -d > t.js && /usr/local/bin/node t.js 2>&1 | tail -2" % b64))
run("rm -rf /tmp/sqlprobe")
cli.close()
