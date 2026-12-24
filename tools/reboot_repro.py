# -*- coding: utf-8 -*-
"""配网循环重启复现：复位→首次引导→PC 关联→并发模拟 v4 页面开场请求
（scan/wlist/txt-fm/txt-net/wx），监视串口抓复位现场（rst:/Guru/Brownout/abort）。"""
import subprocess
import threading
import time

import serial

log = bytearray()
stop = False
REBOOT_MARKS = (b"rst:", b"Guru", "Brownout".encode(), b"abort()", b"assert",
                b"Rebooting", b"panic", b"backtrace", b"Backtrace")
hits = []


def reader():
    s2 = serial.Serial('COM3', 115200, timeout=1)
    while not stop:
        d = s2.read(512)
        if d:
            log.extend(d)
            tail = log[-400:]
            for m in REBOOT_MARKS:
                if m in tail and m not in [h[0] for h in hits]:
                    hits.append((m, time.time()))
    s2.close()


def sh(*a):
    r = subprocess.run(a, capture_output=True)
    return (r.stdout + r.stderr).decode('gbk', 'replace')


t = threading.Thread(target=reader, daemon=True)
t.start()
time.sleep(16)  # 复位→首次引导起 AP

r = sh('netsh', 'wlan', 'connect', 'name=My4732Radio-0468', 'interface=WLAN 2')
print('connect:', r.strip()[:40])
time.sleep(9)
print('assoc:', 'My4732Radio-0468' in sh('netsh', 'wlan', 'show', 'interfaces'))

# v4 页面开场并发请求（每类带重试，模拟页面轮询行为，总窗口 ~90s）
urls = ["http://192.168.4.1/api/scan", "http://192.168.4.1/api/wifi/list",
        "http://192.168.4.1/api/txt/fm", "http://192.168.4.1/api/txt/net",
        "http://192.168.4.1/api/weather/cfg", "http://192.168.4.1/api/status"]
t0 = time.time()
rnd = 0
while time.time() - t0 < 90:
    rnd += 1
    procs = [subprocess.Popen(['curl', '-s', '-m', '10', '-o', '/dev/null',
                               '-w', u.split('/api')[-1] + ' %{http_code} %{time_total}s\\n', u],
                              stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
             for u in urls]
    for p in procs:
        try:
            out = p.communicate(timeout=15)[0].decode('utf-8', 'replace').strip()
            if out:
                print('r%d %s' % (rnd, out))
        except Exception:
            pass
    if hits:
        break
    time.sleep(1.5)

print('== 重启标志命中:', [(m.decode(), round(ts - t0, 1)) for m, ts in hits])
time.sleep(2)
stop = True
t.join(timeout=3)
txt = bytes(log).decode('utf-8', 'replace')
print('---- 命中点上下文 ----')
low = txt.encode('utf-8', 'replace').lower()
pos = 0
shown = 0
for m, _ in hits:
    i = low.find(m.lower(), pos)
    if i < 0:
        continue
    a = max(0, i - 500)
    b = min(len(txt), i + 1800)
    print('=== 上下文 @%d ===' % i)
    print(txt[a:b])
    pos = b
    shown += 1
    if shown >= 2:
        break
print('---- 串口头部（boot#1 开局 1200 字节）----')
print(txt[:1200])
