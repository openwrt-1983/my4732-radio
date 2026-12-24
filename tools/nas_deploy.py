#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""NAS OTA 部署器（docs/OTA与心跳上报方案.md 附录 M；实战形态=零配置部署）

密钥认证（先跑 tools/nas_keysetup.py 注入公钥；本脚本不含任何凭证）。

用法：
  python tools/nas_deploy.py --probe                # 探查（目录/日志/docker）
  python tools/nas_deploy.py --deploy [--project x] # 部署/更新发布产物

实战定档（2026-10-01 首部署验证通过）：
  - 群晖该机 **SFTP 子系统被禁** → 文件走 exec 通道（cat 管道）；
  - autopush **无 docker daemon 权限**（sudo 要密码，不硬试）→ **零配置部署**：
    心跳=web/<project>/hb 实体空文件（GET 200，设备端判 code==200 即成功，OtaAgent.cpp）；
    manifest 防缓存=设备端 ?t= 缓存破坏兜底（nginx 静态文件本身不缓存，无 CDN 场景成立）；
    → 不写任何 nginx conf、无需 reload；未来如需 no-store/限流再走 conf/（挂载存在）+
      用户在 Container Manager 手动重启容器。
  - 上传原子性：.tmp + mv；完整性：exec cat 回读本地 sha256 比对。

运行环境：C:/.platformio/penv/Scripts/python.exe（paramiko 所在）。
"""
import argparse
import hashlib
import json
import os

import paramiko

HOST, PORT, USER = "192.168.30.100", 2222, "autopush"
WEBROOT = "/volume2/docker/nginx-ota/web"
LOG = "/volume2/docker/nginx-ota/logs/access.log"
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REL = os.path.join(ROOT, ".pio", "build", "lilygo-t-display-s3", "release")
KEY = os.path.expanduser("~/.ssh/id_ed25519")


def connect():
    cli = paramiko.SSHClient()
    cli.load_system_host_keys()
    k = paramiko.Ed25519Key.from_private_key_file(KEY)
    cli.connect(HOST, port=PORT, username=USER, pkey=k, timeout=15,
                allow_agent=False, look_for_keys=False)
    return cli


def run(cli, cmd, timeout=300, data=None):
    _, o, e = cli.exec_command(cmd, timeout=timeout)
    if data is not None:
        o.channel.sendall(data)
        o.channel.shutdown_write()
    return o.read(), e.read().decode("utf-8", "replace")


def probe(cli):
    _, e = run(cli, "ls -la %s/.. %s 2>&1 | head -20" % (WEBROOT, WEBROOT), timeout=15)
    print("目录:\n" + e)
    out, _ = run(cli, "tail -3 %s 2>/dev/null" % LOG, timeout=15)
    print("日志尾:\n" + out.decode("utf-8", "replace"))
    out, _ = run(cli, "export PATH=$PATH:/usr/local/bin && docker ps --format '{{.Names}}|{{.Ports}}' 2>&1 | head -5", timeout=15)
    print("docker:\n" + out.decode("utf-8", "replace"))


def deploy(cli, project):
    fwdir = "%s/%s/fw" % (WEBROOT, project)
    man_path = os.path.join(REL, "manifest.json")
    if not os.path.isfile(man_path):
        raise SystemExit("缺 %s（先 python tools/release_fw.py）" % man_path)
    man = json.load(open(man_path, encoding="utf-8"))
    bin_name = os.path.basename(man["url"].replace("\\", "/"))

    out, e = run(cli, "mkdir -p %s && printf '' > %s/%s/hb && echo OK" % (fwdir, WEBROOT, project), timeout=15)
    if b"OK" not in out:
        raise SystemExit("目录创建失败: " + e)

    local_bin = os.path.join(REL, bin_name)
    local_sha = hashlib.sha256(open(local_bin, "rb").read()).hexdigest()
    for local, name in ((local_bin, bin_name), (man_path, "manifest.json")):
        data = open(local, "rb").read()
        tmp = "%s/.%s.tmp" % (fwdir, name)
        out, _ = run(cli, "cat > '%s' && wc -c < '%s'" % (tmp, tmp), data=data)
        n = int(out.decode().strip() or 0)
        if n != len(data):
            raise SystemExit("%s 写短 %d/%d" % (name, n, len(data)))
        run(cli, "mv '%s' '%s/%s'" % (tmp, fwdir, name))
        print("[up] %s %d bytes" % (name, n))

    out, _ = run(cli, "cat '%s/%s'" % (fwdir, bin_name), timeout=600)
    if hashlib.sha256(out).hexdigest() != local_sha:
        raise SystemExit("远端 sha 不一致（重跑本脚本重传）")
    print("[sha] 比对 OK：%s…" % local_sha[:20])
    print("[done] %s/%s/fw/{manifest.json,%s} + hb" % (WEBROOT, project, bin_name))
    print("[统计] grep 'GET /%s/hb' %s | grep -v 'epoch=0' | grep -oE 'sn=[0-9A-F]{12}' | sort -u | wc -l" % (project, LOG))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--probe", action="store_true")
    ap.add_argument("--deploy", action="store_true")
    ap.add_argument("--project", default="my4732radio")
    a = ap.parse_args()
    cli = connect()
    print("[conn] 密钥认证 OK")
    try:
        if a.probe:
            probe(cli)
        if a.deploy:
            deploy(cli, a.project)
        if not a.probe and not a.deploy:
            probe(cli)
    finally:
        cli.close()


if __name__ == "__main__":
    main()
