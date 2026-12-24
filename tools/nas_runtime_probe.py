#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""NAS 运行时探测（一次性）：node/python3/端口/npm"""
import paramiko
import os

cli = paramiko.SSHClient()
cli.load_system_host_keys()
k = paramiko.Ed25519Key.from_private_key_file(os.path.expanduser("~/.ssh/id_ed25519"))
cli.connect("192.168.30.100", port=2222, username="autopush", pkey=k, timeout=15,
            allow_agent=False, look_for_keys=False)


def run(cmd, t=20):
    _, o, e = cli.exec_command(cmd, timeout=t)
    return (o.read().decode("utf-8", "replace") + e.read().decode("utf-8", "replace")).strip()


print("[node 探测]")
print(run("which node npm 2>/dev/null; ls /usr/local/bin/node 2>/dev/null; "
          "ls -d /volume*/@appstore/Node* 2>/dev/null; node -v 2>&1 | head -1"))
print("[绝对路径 node]")
print(run("/usr/local/bin/node -v 2>&1; /usr/local/bin/node -e 'console.log(456)' 2>&1"))
print("[node 真身与链接]")
print(run("ls -la /usr/local/bin/node /usr/local/bin/npm 2>/dev/null"))
print(run("find /volume2/@appstore/Node.js_v20 -maxdepth 4 -name node -type f 2>/dev/null | head -3"))
print("[PATH 实况]")
print(run("echo $PATH"))
print("[python3 模块]")
print(run("python3 -c 'import cgi, sqlite3, hashlib, secrets, http.server; print(123)'"))
print("[端口 20002]")
print(run("netstat -ltn 2>/dev/null | grep -w 20002 || echo PORT_FREE"))
cli.close()
