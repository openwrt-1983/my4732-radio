#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""better-sqlite3 镜像路线实测（npmmirror binary host）"""
import base64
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


cmd = (
    "export PATH=/usr/local/bin:$PATH "
    "&& rm -rf /tmp/sqlprobe && mkdir -p /tmp/sqlprobe && cd /tmp/sqlprobe "
    "&& npm init -y >/dev/null 2>&1 "
    "&& npm_config_registry=https://registry.npmmirror.com "
    "npm_config_better_sqlite3_binary_host_mirror=https://registry.npmmirror.com/-/binary/better-sqlite3 "
    "timeout 200 npm install better-sqlite3 --no-audit --no-fund 2>&1 | tail -3"
)
print("[npmmirror 安装]")
print(run(cmd))
js = ("const D=require('better-sqlite3');"
      "const d=new D(':memory:');"
      "d.exec('CREATE TABLE t(a)');"
      "d.prepare('INSERT INTO t VALUES(?)').run(42);"
      "console.log('SQLITE_OK', d.prepare('SELECT a FROM t').get().a);")
b64 = base64.b64encode(js.encode()).decode()
print("[读写实测]")
print(run("cd /tmp/sqlprobe && echo %s | base64 -d > t.js && /usr/local/bin/node t.js 2>&1 | tail -2" % b64))
cli.close()
