#!/usr/bin/python
"""install_saver.py - make a PowerPC screen saver usable on today's macOS.

usage: install_saver.py PATH/TO/Some.saver [--uninstall]

Creates ~/Library/Screen Savers/<Name> (PowerPC).saver: a copy of the native shim saver
(ROOT/savers/BehistunSaverShim.saver) with the original saver inside it, a unique class name, and the
Behistun install folder recorded. Pick it in System Settings > Screen Saver; when it runs, the
original runs full screen through Behistun (the small preview only shows its name).
"""
from __future__ import with_statement      # (Python 2.5: with Leopard only)
import hashlib, os, plistlib, shutil, struct, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
SHIM = os.path.join(ROOT, 'savers', 'BehistunSaverShim.saver')
PLACEHOLDER = '000000000000'
PPC = (18, 0x01000012)      # 32-bit, 64-bit
DEST_DIR = os.path.expanduser('~/Library/Screen Savers')



def has_ppc(path):
    try:
        with open(path, 'r') as f:
            hdr = f.read(8)
            if len(hdr) < 8:
                return False
            magic, n = struct.unpack('>II', hdr)
            if magic in (0xfeedface, 0xfeedfacf):
                return n in PPC
            if magic == 0xcafebabe and n < 64:
                for _ in range(n):
                    ent = f.read(20)
                    if len(ent) == 20 and struct.unpack('>I', ent[:4])[0] in PPC:
                        return True
    except IOError:
        pass
    return False

def main(argv):
    if len(argv) < 2:
        sys.exit(__doc__)
    src = os.path.abspath(argv[1].rstrip('/'))
    name = os.path.splitext(os.path.basename(src))[0]
    dest = os.path.join(DEST_DIR, '%s (PowerPC).saver' % name)
    if '--uninstall' in argv:
        shutil.rmtree(dest, ignore_errors=True)
        print('removed %s' % dest)
        return
    if not os.path.isdir(src) or not src.endswith('.saver'):
        sys.exit('not a .saver bundle: %s' % src)
    if not os.path.isdir(SHIM):
        sys.exit('missing %s - reinstall Behistun' % SHIM)
    src_pl = os.path.join(src, 'Contents', 'Info.plist')
    src_exe = None
    if os.path.isfile(src_pl):
        try:
            ex = plistlib.readPlist(src_pl).get('CFBundleExecutable')
            if ex:
                src_exe = os.path.join(src, 'Contents', 'MacOS', ex)
        except Exception:
            pass
    if not src_exe or not has_ppc(src_exe):
        sys.exit('no PowerPC code in %s (Intel-only screen savers are not supported by Behistun)' % src)
    uid = hashlib.sha1(src.encode('utf-8')).hexdigest()[:12].encode('ascii')
    if not os.path.isdir(DEST_DIR):
        os.makedirs(DEST_DIR)
    shutil.rmtree(dest, ignore_errors=True)
    shutil.copytree(SHIM, dest, symlinks=True)
    shutil.copytree(src, os.path.join(dest, 'Contents', 'Resources', 'Original.saver'), symlinks=True)
    exe = os.path.join(dest, 'Contents', 'MacOS', 'BehistunSaverShim')
    data = open(exe, 'r').read()
    open(exe, 'w').write(data.replace('BehistunSaverShim_' + PLACEHOLDER, 'BehistunSaverShim_' + uid))
    pl_path = os.path.join(dest, 'Contents', 'Info.plist')
    pl = plistlib.readPlist(pl_path)
    pl['NSPrincipalClass'] = 'BehistunSaverShim_' + uid.decode('ascii')
    pl['CFBundleIdentifier'] = 'io.github.behistun.savershim.' + uid.decode('ascii')
    pl['CFBundleName'] = '%s (PowerPC)' % name
    pl['BehistunRoot'] = ROOT
    plistlib.writePlist(pl, pl_path)
    subprocess.call(['xattr', '-dr', 'com.apple.quarantine', dest])
    subprocess.call(['codesign', '-f', '-s', '-', dest], stderr=open(os.devnull, 'w'))
    print('installed %s' % dest)
    print('Choose "%s (PowerPC)" in System Preferences > Desktop & Screen Saver.' % name)


if __name__ == '__main__':
    main(sys.argv)
