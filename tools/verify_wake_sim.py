#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""唤醒吞拍 sim 断言（docs/亮度变暗方案.md §10.5）

md5 全帧断言对两侧"已派发事件集"必须一致（stub RSSI 抖动按 radio_get_status
调用计数，radio_stub.cpp）——这是互审 P1-1 修正后的断言设计。
"确实唤醒了"由 stub stderr 的 [bl-stub] woke 计数断言（互审 P2-3）。
"""
import hashlib
import subprocess
import re
import sys

SCENES = {
    # 场景: (帧数, raw 输出)
    "wakebase":   (60,  "sim/wk_base.raw"),
    "wakerot":    (60,  "sim/wk_rot.raw"),
    "wakerot2":   (90,  "sim/wk_rot2.raw"),
    "wakerot_ref":(90,  "sim/wk_rot_ref.raw"),
    "wakeclick":  (60,  "sim/wk_click.raw"),
    "offbase":    (60,  "sim/wk_offbase.raw"),
    "wakeregr":   (60,  "sim/wk_regr.raw"),
    "wakehold":   (60,  "sim/wk_hold.raw"),
    "wakehold2":  (60,  "sim/wk_hold2.raw"),
    "wakekey":    (60,  "sim/wk_key.raw"),
    "wakekey2":   (60,  "sim/wk_key2.raw"),
    "wakekey_ref":(60,  "sim/wk_key_ref.raw"),
}

def run(scene, frames, out):
    r = subprocess.run(["sim/sim.exe", scene, str(frames), out],
                       capture_output=True, cwd=".", text=True, encoding="utf-8", errors="replace")
    if f"{out} written" not in (r.stdout or ""):
        print(f"FAIL run {scene}:", (r.stderr or "")[-300:])
        sys.exit(1)
    return r.stderr or ""

def md5(path):
    return hashlib.md5(open(path, "rb").read()).hexdigest()

def woke_cnt(log):
    return len(re.findall(r"\[bl-stub\] woke", log))

def vol_cnt(log):
    # 只数真实按键 nudge（t<2000ms）：radio_init 的音量恢复也走 radio_cmd_volume
    # （t=墙钟大数），须排除基线
    return len(re.findall(r"\[stub\] volume=\d+ t=(\d{1,4})\n", log))

fails = []
def check(name, cond, detail=""):
    print(("  PASS " if cond else "  FAIL ") + name + (f" | {detail}" if detail else ""))
    if not cond:
        fails.append(name)

logs = {}
for sc, (fr, out) in SCENES.items():
    logs[sc] = run(sc, fr, out)

print("== 门① 吞拍断言（md5 相等=首拍零副作用）==")
check("wakerot == wakebase（旋转被吞，频率 97.40 不变）", md5(SCENES["wakerot"][1]) == md5(SCENES["wakebase"][1]))
check("wakerot 唤醒计数=1", woke_cnt(logs["wakerot"]) == 1, f"woke={woke_cnt(logs['wakerot'])}")
check("wakeclick == offbase（中键被吞，模式仍 AUTO）", md5(SCENES["wakeclick"][1]) == md5(SCENES["offbase"][1]))
check("wakeclick 唤醒计数=1", woke_cnt(logs["wakeclick"]) == 1)
check("wakehold == offbase（慢按整段+补发沿全吞）", md5(SCENES["wakehold"][1]) == md5(SCENES["offbase"][1]))
check("wakehold2 == offbase（长按不弹菜单）", md5(SCENES["wakehold2"][1]) == md5(SCENES["offbase"][1]))
check("wakekey == offbase（音量键被吞，nudge=0）",
      md5(SCENES["wakekey"][1]) == md5(SCENES["offbase"][1]) and vol_cnt(logs["wakekey"]) == 0,
      f"vol={vol_cnt(logs['wakekey'])}")

print("== 门② 守窗后放行（对照两侧已派发事件集一致：{CLICK,UP}）==")
check("wakerot2 == wakerot_ref（帧 40 旋转放行=97.50，首拍吞零副作用）",
      md5(SCENES["wakerot2"][1]) == md5(SCENES["wakerot_ref"][1]))
check("wakerot2 唤醒计数=1（仅首拍）", woke_cnt(logs["wakerot2"]) == 1, f"woke={woke_cnt(logs['wakerot2'])}")

print("== 门③ 无熄屏回归（守卫不激活）==")
check("wakeregr != wakebase（立即执行：MANUAL+97.50）", md5(SCENES["wakeregr"][1]) != md5(SCENES["wakebase"][1]))
check("wakeregr 唤醒计数=0", woke_cnt(logs["wakeregr"]) == 0)
check("wakekey_ref nudge=2（边沿+repeat，对照）", vol_cnt(logs["wakekey_ref"]) == 2, f"vol={vol_cnt(logs['wakekey_ref'])}")
check("wakekey2 nudge=1（按住中熄屏，repeat 被 ping 拦住）", vol_cnt(logs["wakekey2"]) == 1, f"vol={vol_cnt(logs['wakekey2'])}")
check("wakekey2 != wakekey_ref（少一次 nudge，弹窗音量不同）", md5(SCENES["wakekey2"][1]) != md5(SCENES["wakekey_ref"][1]))

print(f"\n结果：{'ALL PASS' if not fails else 'FAILED: ' + '; '.join(fails)}")
sys.exit(1 if fails else 0)
