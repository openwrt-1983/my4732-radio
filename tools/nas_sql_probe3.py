#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""sql.js（纯 wasm SQLite，零编译）实测"""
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


print("[sql.js 安装（npmmirror）]")
print(run("export PATH=/usr/local/bin:$PATH && rm -rf /tmp/sqlprobe3 && mkdir -p /tmp/sqlprobe3 && cd /tmp/sqlprobe3 && "
          "npm init -y >/dev/null 2>&1 && "
          "npm_config_registry=https://registry.npmmirror.com timeout 120 npm install sql.js --no-audit --no-fund 2>&1 | tail -3"))
js = (
    "const initSqlJs = require('sql.js');"
    "initSqlJs().then(SQL => {"
    "  const db = new SQL.Database();"
    "  db.run('CREATE TABLE t(a INTEGER)');"
    "  db.run('INSERT INTO t VALUES (42)');"
    "  const r = db.exec('SELECT a FROM t');"
    "  const data = db.export();"
    "  console.log('SQLJS_OK', r[0].values[0][0], 'export_bytes=' + data.length);"
    "});"
)
b64 = base64.b64encode(js.encode()).decode()
print("[读写+导出实测]")
print(run("cd /tmp/sqlprobe3 && echo %s | base64 -d > t.js && /usr/local/bin/node t.js 2>&1 | tail -2" % b64))
run("rm -rf /tmp/sqlprobe3")
cli.close()
