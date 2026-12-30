#!/usr/bin/python
"""export_from_sl.py - collect the Snow Leopard files Behistun needs.

usage: export_from_sl.py MANIFEST.tsv.gz DEST                 (ON Snow Leopard)
       export_from_sl.py MANIFEST.tsv.gz DEST --root DIR      (from an extracted Snow Leopard tree,
                                                                e.g. the install DVD: import/dvd)
Runs with Python 2.6 (Snow Leopard), 2.7 or 3.

Reads manifest.tsv.gz (relpath, method, size, sha1) and builds DEST/root/<relpath>:
    copy        the file as is
    deref       the file a symlink points to, as a plain file
    thin:ARCH   only the ARCH (PowerPC) slice of a universal binary (lipo -thin)
    fat         the whole universal binary
    link:T      a symlink to T
    optional    copied when present (machine-wide /Library content), never verified
Every copied file is checked against the manifest sha1; mismatches are listed in DEST/mismatch.txt
(a different 10.6 build or a modified system) and the export continues.
"""
from __future__ import print_function
import gzip, hashlib, os, shutil, subprocess, sys, struct, unicodedata

ROOT = ''          # '' = this system; else an extracted Snow Leopard tree


def _xattr_lib():
    """getxattr / setxattr from libc (Python 3 on macOS has no xattr module)"""
    import ctypes, ctypes.util
    lib = ctypes.CDLL(ctypes.util.find_library('c') or '/usr/lib/libSystem.B.dylib', use_errno=True)
    lib.getxattr.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint32, ctypes.c_int]
    lib.getxattr.restype = ctypes.c_ssize_t
    lib.setxattr.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint32, ctypes.c_int]
    lib.setxattr.restype = ctypes.c_int
    return lib


def _copy_finderinfo(src, out):
    import ctypes
    lib = _xattr_lib()
    buf = ctypes.create_string_buffer(32)
    n = lib.getxattr(_b(src), b'com.apple.FinderInfo', buf, 32, 0, 0x0001)   # XATTR_NOFOLLOW
    if n == 32:
        lib.setxattr(_b(out), b'com.apple.FinderInfo', buf, 32, 0, 0x0001)


def _b(p):
    return p if isinstance(p, bytes) else p.encode('utf-8', 'surrogateescape') if sys.version_info[0] >= 3 else p


def copy_mac_meta(src, out):
    """Carry the Finder info (type/creator) and the resource fork over to the exported copy.
    CFM finds shared libraries ('shlb') by file type and reads their 'cfrg' resource, and
    suitcase fonts and QuickTime's .rsrc files live entirely in the resource fork, so a plain
    data-fork copy is not enough. tar on 10.6 stores both as ._ entries; today's tar restores them."""
    try:
        import xattr
    except ImportError:
        xattr = None
    if xattr is not None and hasattr(xattr, 'getxattr'):
        try:
            fi = xattr.getxattr(src, 'com.apple.FinderInfo')
            xattr.setxattr(out, 'com.apple.FinderInfo', fi)
        except (IOError, OSError, KeyError):
            pass
    else:
        try:
            _copy_finderinfo(src, out)
        except Exception:
            pass
    try:
        rs = src + '/..namedfork/rsrc'
        if os.path.getsize(rs) > 0:
            shutil.copyfile(rs, out + '/..namedfork/rsrc')
    except (IOError, OSError):
        pass


def sha1(path):
    h = hashlib.sha1()
    f = open(path, 'rb')
    while 1:
        b = f.read(1 << 20)
        if not b:
            break
        h.update(b)
    f.close()
    return h.hexdigest()


def resolve(p):
    """realpath, but inside ROOT: an absolute symlink in the tree means ROOT/<target>."""
    if not ROOT:
        return os.path.realpath(p)
    done = ''
    parts = [x for x in p[len(ROOT):].split('/') if x]
    hops = 0
    while parts:
        c = parts.pop(0)
        if c == '.':
            continue
        if c == '..':
            done = done.rsplit('/', 1)[0]
            continue
        cand = done + '/' + c
        full = ROOT + cand
        if os.path.islink(full) and hops < 40:
            hops += 1
            t = os.readlink(full)
            if t.startswith('/'):
                done = ''
            parts = [x for x in t.split('/') if x] + parts
        else:
            done = cand
    return ROOT + done


def find_src(rel):
    """/rel, or the same name in the other Unicode normal form (HFS+ vs. the manifest)."""
    cands = [rel]
    try:
        u = rel if sys.version_info[0] >= 3 else rel.decode('utf-8')
        for form in ('NFD', 'NFC'):
            q = unicodedata.normalize(form, u)
            if sys.version_info[0] < 3:
                q = q.encode('utf-8')
            if q not in cands:
                cands.append(q)
    except Exception:
        pass
    for r in cands:
        d, b = os.path.split(r)
        p = (resolve(ROOT + '/' + d) if ROOT else '/' + d) + '/' + b
        if os.path.lexists(p):
            return p
    return None


CPU = {'ppc': (18, None), 'ppc7400': (18, 10), 'ppc970': (18, 100), 'ppc64': (0x01000012, None),
       'i386': (7, None), 'x86_64': (0x01000007, None)}


def py_thin(src, arch, dst):
    """lipo -thin without lipo (a Mac without the developer tools): the slice is copied as is."""
    want = CPU.get(arch)
    if want is None:
        return False
    f = open(src, 'rb')
    h = f.read(8)
    if len(h) < 8 or h[:4] != b'\xca\xfe\xba\xbe':
        return False
    n = struct.unpack('>I', h[4:])[0]
    arches = [struct.unpack('>iiIII', f.read(20)) for i in range(n)]
    pick = [a for a in arches if a[0] == want[0] and (want[1] is None or a[1] & 0xffffff == want[1])]
    if not pick:
        return False
    f.seek(pick[0][2])
    open(dst, 'wb').write(f.read(pick[0][3]))
    return True


def lipo_thin(src, arch, dst):
    # (py_thin first: on today's macOS without the developer tools, /usr/bin/lipo only offers to install them)
    if py_thin(src, arch, dst):
        return True
    # lipo only for what py_thin cannot read (a 64-bit fat header): a thin file needs no thinning, and on a
    # Mac without the developer tools each lipo call put up their install dialog
    try:
        if open(src, 'rb').read(4) != b'\xca\xfe\xba\xbf':
            return False
    except (IOError, OSError):
        return False
    try:
        if subprocess.call(['lipo', src, '-thin', arch, '-output', dst],
                           stderr=open('/dev/null', 'w')) == 0:
            return True
    except OSError:
        pass
    return False


def main():
    global ROOT
    args = sys.argv[1:]
    if '--root' in args:
        i = args.index('--root')
        ROOT = os.path.realpath(args[i + 1]).rstrip('/')
        del args[i:i + 2]
    if len(args) == 3:          # (the older form: MANIFEST DUMP_TEXT_PPC|- DEST)
        del args[1]
    if len(args) != 2:
        sys.exit(__doc__)
    manifest, dest = args
    root = os.path.join(dest, 'root')
    if not os.path.isdir(root):
        os.makedirs(root)
    entries = [l.decode('utf-8').rstrip('\n').split('\t') if sys.version_info[0] >= 3 else l.rstrip('\n').split('\t')
               for l in gzip.open(manifest) if l.strip()]
    mism = []
    missing = []
    n = 0
    for rel, method, size, want in entries:
        n += 1
        if n % 5000 == 0:
            print('  %d / %d' % (n, len(entries)))
            sys.stdout.flush()
        out = os.path.join(root, rel)
        d = os.path.dirname(out)
        if method.startswith('link:'):
            # Machine-wide /Library content (iWork '09's frameworks on the reference Mac) is optional, and
            # so are its links: made where the source has them. Made regardless, a source without iWork
            # (an install DVD) left 61 dangling links in ROOT/Library/Application Support/iWork '09, which
            # hid the real iWork installed later (Pages: "Library not loaded: ... Inventor").
            if rel.startswith('Library/') and not os.path.lexists(os.path.join(ROOT or '/', rel)):
                continue
            if not os.path.isdir(d):
                os.makedirs(d)
            if os.path.lexists(out):
                os.remove(out)
            os.symlink(method[5:], out)
            continue
        src = find_src(rel)
        if src is None:
            if method != 'optional':
                missing.append(rel)
            continue
        real = resolve(src)
        if not os.path.isfile(real):
            if method != 'optional':
                missing.append(rel)
            continue
        if not os.path.isdir(d):
            os.makedirs(d)       # (only for what is copied: no empty folders for optional content not there)
        if os.path.lexists(out):
            os.remove(out)
        if method.startswith('thin:'):
            if not lipo_thin(real, method[5:], out):
                shutil.copyfile(real, out)          # already thin
        else:
            shutil.copyfile(real, out)
        copy_mac_meta(real, out)
        try:
            os.chmod(out, os.stat(real).st_mode & 0o777 | 0o200)
        except OSError:
            pass
        if method != 'optional' and want != '-' and sha1(out) != want:
            mism.append(rel)

    # Include Snow Leopard Dashboard WidgetResources (AppleClasses, .parsers, button, ibutton)
    # and built-in Dashboard widgets so Behistun Panel works out of the box on a clean install,
    # and System Profiler's report plug-ins (it can't load this Mac's own; some of Snow Leopard's have PowerPC code).
    for extra in ('System/Library/WidgetResources', 'Library/Widgets', 'System/Library/SystemProfiler'):
        src_dir = find_src(extra)
        out_dir = os.path.join(root, extra)
        if src_dir and os.path.isdir(src_dir) and not os.path.exists(out_dir):
            if not os.path.isdir(os.path.dirname(out_dir)):
                os.makedirs(os.path.dirname(out_dir))
            try:
                shutil.copytree(src_dir, out_dir, symlinks=True)
            except Exception:
                pass

    open(os.path.join(dest, 'mismatch.txt'), 'w').write(''.join(m + '\n' for m in mism))
    open(os.path.join(dest, 'missing.txt'), 'w').write(''.join(m + '\n' for m in missing))
    print('%d entries, %d missing, %d not matching the manifest' % (len(entries), len(missing), len(mism)))
    if missing:
        print('missing (first 10):')
        for m in missing[:10]:
            print('   ', m)


if __name__ == '__main__':
    main()
