#!/usr/bin/env python3
"""fpcmp.py REF.txt OUT.txt [op] : summarize fpprobe differences per op (result mismatches, FPSCR bit differences)."""
import sys, collections
NAMES = {31:'FX',30:'FEX',29:'VX',28:'OX',27:'UX',26:'ZX',25:'XX',24:'VXSNAN',23:'VXISI',22:'VXIDI',21:'VXZDZ',20:'VXIMZ',19:'VXVC',
         18:'FR',17:'FI',16:'C',15:'FL',14:'FG',13:'FE',12:'FU',10:'VXSOFT',9:'VXSQRT',8:'VXCVI'}
def rd(p): return [l.split() for l in open(p) if l.split() and not l.startswith('host_info')]
a, b = rd(sys.argv[1]), rd(sys.argv[2])
only = sys.argv[3] if len(sys.argv) > 3 else None
res = collections.Counter(); bit = collections.Counter(); ex = {}
for x, y in zip(a, b):
    op = x[0]
    if only and op != only: continue
    rx, ry = x[-3], y[-3]; fx, fy = int(x[-1], 16), int(y[-1], 16)
    if rx != ry:
        res[op] += 1; ex.setdefault((op, 'res'), []).append(' '.join(x[1:-3]) + f' ref {rx} got {ry}')
    d = fx ^ fy
    for k, n in NAMES.items():
        if d >> k & 1:
            key = (op, n, 'missing' if fx >> k & 1 else 'extra'); bit[key] += 1
            ex.setdefault(key, []).append(' '.join(x[1:-2]) + f' ref {fx:08x} got {fy:08x}')
for op, n in sorted(res.items()): print(f'{op:8} result mismatches {n}'); [print('    ', e) for e in ex[(op, 'res')][:4]]
for k, n in sorted(bit.items()): print(f'{k[0]:8} {k[1]:7} {k[2]:7} {n}'); [print('    ', e) for e in ex[k][:2]]
