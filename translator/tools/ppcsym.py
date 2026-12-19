#!/usr/bin/env python3
"""ppcsym.py FILE OFFSET... : name the nearest symbol at or below each image-relative address in the
PowerPC slice of a Mach-O file (for ppcx backtraces "image+0xOFFSET"). Reads only the symbol table."""
import struct, sys

def ppc_slice(data):
    magic = struct.unpack('>I', data[:4])[0]
    if magic == 0xcafebabe:
        n = struct.unpack('>I', data[4:8])[0]
        for k in range(n):
            ct, st, off, size, al = struct.unpack('>5I', data[8 + 20 * k: 28 + 20 * k])
            if ct == 18: return off
        sys.exit('no PowerPC slice')
    if magic == 0xfeedface: return 0
    sys.exit('not a 32-bit big-endian Mach-O')

def symbols(path):
    data = open(path, 'rb').read()
    base = ppc_slice(data)
    ncmds = struct.unpack('>I', data[base + 16: base + 20])[0]
    p = base + 28; text = 0; syms = []
    for _ in range(ncmds):
        cmd, size = struct.unpack('>II', data[p:p + 8])
        if cmd == 1 and data[p + 8:p + 24].rstrip(b'\0') == b'__TEXT': text = struct.unpack('>I', data[p + 24:p + 28])[0]
        if cmd == 2:
            symoff, nsyms, stroff, strsize = struct.unpack('>4I', data[p + 8:p + 24])
            for k in range(nsyms):
                strx, typ, sect, desc, val = struct.unpack('>IBBhI', data[base + symoff + 12 * k: base + symoff + 12 * k + 12])
                if typ & 0xe0 or not (typ & 0x0e) == 0x0e: continue     # defined in a section, not a stab
                s = data[base + stroff + strx: data.index(b'\0', base + stroff + strx)].decode('latin-1')
                syms.append((val - text, s))
        p += size
    return sorted(syms)

syms = symbols(sys.argv[1])
for a in sys.argv[2:]:
    a = int(a, 16); best = None
    for v, s in syms:
        if v <= a: best = (v, s)
        else: break
    print(f'{a:#x} {best[1]}+{a - best[0]:#x}' if best else f'{a:#x} ?')
