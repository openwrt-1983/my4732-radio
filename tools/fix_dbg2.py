#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""修复 DBG 转换遗留的多余右括号：DBG("...")); → DBG("...");"""
import io

p = 'lib/RadioUI/RadioUI.cpp'
s = io.open(p, encoding='utf-8').read()
n = 0
out = []
for ln in s.split('\n'):
    t = ln.strip()
    if t.startswith('DBG(') and t.endswith('));'):
        ln = ln[:len(ln) - len(ln.lstrip())] + t[:-2] + ';'
        n += 1
    out.append(ln)
io.open(p, 'w', encoding='utf-8', newline='\n').write(s if n == 0 else '\n'.join(out))
print('fixed %d lines' % n)
