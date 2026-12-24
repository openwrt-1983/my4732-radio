#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""往 gen_fonts.sh 的 CHARS 追加指定字符（幂等）"""
import io

p = 'tools/gen_fonts.sh'
s = io.open(p, encoding='utf-8').read()
i = s.index('CHARS="') + len('CHARS="')
j = s.index('"', i)
chars = s[i:j]
add = ''.join(c for c in '保定燕赵之声' if c not in chars)
s = s[:i] + chars + add + s[j:]
io.open(p, 'w', encoding='utf-8', newline='\n').write(s)
print('added:', add)
