#!/usr/bin/python
# mkos9.py x.c "Name" [creator [gcc options]]: a Mac OS 9 (CFM) application from one C file. gcc's object file is loaded as one section, as it is,
# and the names in IMPORTS are bound by Mac OS 9's Code Fragment Manager. Needs Xcode's gcc-4.0 and Rez.
import os, re, struct, subprocess, sys
src, name = sys.argv[1:3]; creator = (sys.argv + ['????'])[3] if len(sys.argv) > 3 else 'Cl3d'
o = '/tmp/mkos9.o'
subprocess.check_call(['gcc-4.0', '-arch', 'ppc', '-O1', '-fno-gcse', '-fno-loop-optimize', '-w', '-fPIC', '-mcpu=750', '-fno-builtin', '-fno-common', '-fno-exceptions', '-c', src, '-o', o] + sys.argv[4:])
imports = re.findall(r'X\("([^"]+)", "([^"]+)"\)', open(src).read()); imports = [(l.decode('string_escape'), f) for l, f in imports]
b = open(o, 'rb').read(); ncmds = struct.unpack('>I', b[16:20])[0]; p = 28; sym = {}
for i in range(ncmds):
    c, n = struct.unpack('>II', b[p:p + 8])
    if c == 1:
        size = struct.unpack('>I', b[p + 28:p + 32])[0]; nsect = struct.unpack('>I', b[p + 48:p + 52])[0]; image = ['\0'] * size
        for s in range(nsect):
            q = p + 56 + 68 * s; sn = b[q:q + 16].rstrip('\0'); addr, sz, off, al, ro, nr, fl = struct.unpack('>7I', b[q + 32:q + 60])
            if fl & 255 != 1: image[addr:addr + sz] = b[off:off + sz]
            for r in range(nr):
                a, v = struct.unpack('>II', b[ro + 8 * r:ro + 8 * r + 8])
                if not a >> 31 and (v >> 4 & 1 or v & 15 not in (3,)): sys.exit('relocation in %s: %08x %08x' % (sn, a, v))
                if a >> 31 and (a >> 24 & 15) not in (1, 10, 11, 12, 14, 8, 9): sys.exit('relocation in %s: type %d' % (sn, a >> 24 & 15))
    if c == 2:
        so, ns, sto, stn = struct.unpack('>4I', b[p + 8:p + 24])
        for s in range(ns):
            x, t, sc, d, v = struct.unpack('>IBBHI', b[so + 12 * s:so + 12 * s + 12]); e = b.index('\0', sto + x); sym[b[sto + x:e]] = (t, v)
    p += n
image = ''.join(image); image += '\0' * (-len(image) & 15)
und = [k for k in sym if sym[k][0] & 14 == 0]
if und: sys.exit('undefined: ' + ' '.join(und))
main = len(image); image += struct.pack('>IIII', 0, 0, 0, 0); start = sym['_main'][1]
# the code section: make the processor see the instructions in the data section (r2), then go to main
code = struct.pack('>18I', 0x3c800000 | len(image) >> 16, 0x60840000 | len(image) & 65535, 0x7c431378, 0x5484d97e, 0x38840001, 0x7c8903a6, 0x7c00186c, 0x7c0004ac, 0x7c001fac, 0x38630020,
    0x4200fff0, 0x7c0004ac, 0x4c00012c, 0x3d800000 | start >> 16, 0x618c0000 | start & 65535, 0x7d8c1214, 0x7d8903a6, 0x4e800420); tab = sym['_os9imports'][1]
strs = ''; libs = []
def add(s):
    global strs
    r = len(strs); strs += s + '\0'; return r
for l, f in imports:
    if l not in libs: libs.append(l)
order = [k for l in libs for k in range(len(imports)) if imports[k][0] == l]; first = 0; lt = ''; st = ''; rel = []
def pos(a): rel.extend([0xa000 | a >> 16, a & 0xffff])
for l in libs: lt += struct.pack('>IIIIIBBH', add(l), 0, 0, len([1 for x in imports if x[0] == l]), first, 0, 0, 0); first += len([1 for x in imports if x[0] == l])
for j, k in enumerate(order): st += struct.pack('>I', 2 << 24 | add(imports[k][1])); pos(tab + 40 * k + 36); rel.append(0x6000 | j)
pos(main); rel.append(0x6600); rel.append(0x6601)
if len(rel) & 1: rel.append(0x6601)          # (the word behind, unused)
rh = struct.pack('>HHII', 1, 0, len(rel), 0); base = 56 + len(lt) + len(st) + len(rh); ri = ''.join([struct.pack('>H', x) for x in rel]); strs += '\0' * (-len(strs) & 3)
so = base + len(ri); eh = so + len(strs)
load = struct.pack('>iIiIiIIIIIIIII', 1, main, -1, 0, -1, 0, len(libs), len(imports), 1, base, so, eh, 0, 0) + lt + st + rh + ri + strs + '\0\0\0\0'
hs = 40 + 3 * 28 + 4; code += '\0' * (-len(code) & 15); o1 = hs + len(code); off2 = o1 + len(image)
h = 'Joy!peffpwpc' + struct.pack('>IIIIIHHI', 1, 0xb0000000, 0, 0, 0, 3, 2, 0)
h += struct.pack('>iIIIIIBBBB', -1, 0, len(code), len(code), len(code), hs, 0, 4, 4, 0) + struct.pack('>iIIIIIBBBB', -1, 0, len(image), len(image), len(image), o1, 1, 1, 4, 0) + struct.pack('>iIIIIIBBBB', -1, 0, 0, 0, len(load), off2, 4, 4, 4, 0)
open(name, 'wb').write(h + '\0' * (hs - len(h)) + code + image + load)
n = struct.pack('B', len(name.split('/')[-1])) + name.split('/')[-1]; m = 'pwpc' + struct.pack('>HBBIIIHBBIIIHH', 0, 0, 0, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 0); ms = len(m) + 2 + len(n); ms += -ms & 3
cfrg = struct.pack('>IIHHIIIIHH', 0, 0, 0, 1, 0, 0, 0, 0, 0, 1) + m + struct.pack('>H', ms) + n; cfrg += '\0' * (32 + ms - len(cfrg))
hx = lambda s: '$"' + ''.join(['%02x' % ord(c) for c in s]) + '"'
open('/tmp/mkos9.r', 'w').write("data 'cfrg' (0) { %s };\ndata 'SIZE' (-1) { %s };\n" % (hx(cfrg), hx(struct.pack('>HII', 0x58c0, 6 << 20, 4 << 20))))
subprocess.check_call(['Rez', '-a', '-o', name, '/tmp/mkos9.r']); subprocess.check_call(['SetFile', '-t', 'APPL', '-c', creator, name])
print name, len(image), 'bytes,', len(imports), 'imports'
