#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""统一检查点：fprintf 版换 DBG 宏；删掉误插进 refreshTimerCb 的 volpanel 打印"""
import io

p = 'lib/RadioUI/RadioUI.cpp'
lines = io.open(p, encoding='utf-8').read().split('\n')

out = []
skip_fflush = False
changed = 0
for ln in lines:
    if skip_fflush:
        if ln.strip() == 'fflush(stderr);':
            skip_fflush = False
            continue
    t = ln.strip()
    if t.startswith('fprintf(stderr, "[dbg]') or t.startswith('fprintf(stderr, "[dbg]'):
        indent = ln[:len(ln) - len(ln.lstrip())]
        body = t[len('fprintf(stderr, '):].rstrip(';')
        body = body.replace('\\n"', '"')
        ln = indent + 'DBG(' + body + ');'
        changed += 1
        # 若下一行是 fflush 则跳过之（用标记）
        skip_fflush = True  # 仅当下行确为 fflush 时生效
    out.append(ln)

s = '\n'.join(out)

bad = '''        lv_obj_add_flag(volPanel, LV_OBJ_FLAG_HIDDEN);
    DBG("[dbg] volpanel ok");
        s_volShowAt = 0;'''
good = '''        lv_obj_add_flag(volPanel, LV_OBJ_FLAG_HIDDEN);
        s_volShowAt = 0;'''
if bad in s:
    s = s.replace(bad, good)
    print('removed misplaced volpanel dbg')

io.open(p, 'w', encoding='utf-8', newline='\n').write(s)
print('converted %d checkpoints' % changed)
