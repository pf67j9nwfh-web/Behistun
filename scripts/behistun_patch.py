#!/usr/bin/env python
# behistun_patch.py [--unpatch|--check] App.app ...
# Makes a PowerPC application open with a double-click: its main executable becomes a fat file holding
# the original PowerPC code plus the native launcher (rlaunch, arm64), which hands it to ppcx. Name,
# icon, bundle id, document types and the app's own files stay as they are. The original executable is kept as
# Contents/Resources/behistun-original-executable; --unpatch puts it back.
# Classic Carbon (CFM/PEF) apps keep their PEF file; a native stub is added next to it (patch_cfm).
# A Universal app with only 32-bit Intel code (PowerPC + i386) is patched too: today's macOS runs no
# i386 code, so the patched executable keeps the PowerPC code and the launcher (the i386 part stays
# in the backup, which --unpatch puts back).
# Exit status: 0 patched / already patched, 2 not a PowerPC-only app, 1 error.
from __future__ import with_statement
import sys, os, struct, plistlib, subprocess, shutil   # Python 2.5 and 2.6 (Leopard's, Snow Leopard's, via ROOT/rpython) and 3
# plistlib's old functions are gone in Python 3.9
if not hasattr(plistlib, "readPlist"):
    def _rp(path):
        with open(path, "rb") as f: return plistlib.load(f)
    def _rps(data): return plistlib.loads(data if isinstance(data, bytes) else data.encode("utf-8"))
    def _wp(value, path):
        with open(path, "wb") as f: plistlib.dump(value, f)
    plistlib.readPlist, plistlib.readPlistFromString, plistlib.writePlist = _rp, _rps, _wp

HERE = os.path.dirname(os.path.realpath(__file__))
STUB = os.environ.get('ROSETTA_STUB') or os.path.join(HERE, 'rlaunch')
CPU_PPC, CPU_PPC64, CPU_X86, CPU_X64, CPU_ARM64 = 18, 0x01000012, 7, 0x01000007, 0x0100000c
NATIVE = (CPU_X64, CPU_ARM64)
JOY, X755 = 'Joy!peff'.encode('ascii'), int('755', 8)    # (2.5 has neither b'' nor 0o)

def native_stub():
    """the launcher's native slices (arm64; x86_64 too in an older rlaunch)"""
    return [s for s in slices(open(STUB, 'rb').read()) if s[0] in NATIVE]

def slices(data):
    m = struct.unpack('>I', data[:4])[0]
    if m == 0xcafebabe:
        n = struct.unpack('>I', data[4:8])[0]
        out = []
        for i in range(n):
            ct, cs, off, sz, al = struct.unpack('>5I', data[8 + 20 * i:28 + 20 * i])
            out.append((ct, cs, data[off:off + sz], al))
        return out
    if m == 0xfeedface: ct, cs = struct.unpack('>II', data[4:12]); return [(ct, cs, data, 12)]
    if m == 0xfeedfacf: ct, cs = struct.unpack('>II', data[4:12]); return [(ct, cs, data, 12)]
    if m in (0xcefaedfe, 0xcffaedfe): ct, cs = struct.unpack('<II', data[4:12]); return [(ct, cs, data, 14 if ct == CPU_ARM64 else 12)]
    return None

def fat(sl):
    hdr = struct.pack('>II', 0xcafebabe, len(sl))
    off = 4096; body = []; arch = hdr[:0]
    for ct, cs, d, al in sl:
        if ct == CPU_ARM64 and al < 14: al = 14
        a = 1 << al
        off = (off + a - 1) & ~(a - 1)
        arch += struct.pack('>5I', ct, cs, off, len(d), al)
        body.append((off, d)); off += len(d)
    out = [hdr + arch]; at = len(out[0])
    for o, d in body: out += [struct.pack('%dx' % (o - at)), d]; at = o + len(d)
    return hdr[:0].join(out)

def plist_path(app):
    """Info.plist, or Info-macos.plist (old Carbon bundles such as AppleWorks 6)"""
    for n in ('Info.plist', 'Info-macos.plist'):
        pl = os.path.join(app, 'Contents', n)
        if os.path.exists(pl): return pl
    return os.path.join(app, 'Contents', 'Info.plist')

def info(app):
    pl = plist_path(app)
    try: p = plistlib.readPlist(pl)
    except Exception:
        out = subprocess.Popen(['plutil', '-convert', 'xml1', '-o', '-', pl], stdout=subprocess.PIPE).communicate()[0]
        p = plistlib.readPlistFromString(out)
    exe = p.get('CFBundleExecutable') or os.path.splitext(os.path.basename(app.rstrip('/')))[0]
    return os.path.join(app, 'Contents', 'MacOS', exe)

def backup_path(app): return os.path.join(app, 'Contents', 'Resources', 'behistun-original-executable')

def refresh(app):
    subprocess.call(['xattr', '-dr', 'com.apple.quarantine', app], stderr=open(os.devnull, 'w'))
    os.utime(app, None)
    subprocess.call(['/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister', '-f', app])

PLIST_BACKUP = ('Contents', 'Resources', 'behistun-original-Info.plist')
CFM_STUB = 'behistun-launch'

def read_plist(app):
    pl = plist_path(app)
    try: return plistlib.readPlist(pl)
    except Exception:
        out = subprocess.Popen(['plutil', '-convert', 'xml1', '-o', '-', pl], stdout=subprocess.PIPE).communicate()[0]
        return plistlib.readPlistFromString(out)

def patch_cfm(app, exe):
    """Classic Carbon (CFM/PEF) app: a PEF file cannot become fat, so the native stub is added as
    Contents/MacOS/behistun-launch and Info.plist points at it; BehistunOriginalExecutable keeps the
    PEF name for the behistun script. Info.plist is backed up first (--unpatch restores it)."""
    stub = native_stub()
    if not stub: print('no native stub in %s' % STUB); return 1
    pl_path = plist_path(app)
    bak = os.path.join(app, *PLIST_BACKUP)
    if not os.path.isdir(os.path.dirname(bak)): os.makedirs(os.path.dirname(bak))
    if not os.path.exists(bak): shutil.copy2(pl_path, bak)
    p = read_plist(app)
    p['BehistunOriginalExecutable'] = os.path.basename(exe)
    p['CFBundleExecutable'] = CFM_STUB
    # macOS 10.14 asks for the camera / microphone only for an app that says why (and ends one that
    # opens the camera without saying it)
    nm = p.get('CFBundleName') or os.path.basename(app)[:-4]
    p.setdefault('NSCameraUsageDescription', '%s (a PowerPC app run by Behistun) uses the camera for video capture.' % nm)
    p.setdefault('NSMicrophoneUsageDescription', '%s (a PowerPC app run by Behistun) uses the microphone for sound input.' % nm)
    p.setdefault('NSLocalNetworkUsageDescription', 'This allows the PowerPC application to find file servers and other computers on your network.')
    p.setdefault('NSAppleEventsUsageDescription', '%s (a PowerPC app run by Behistun) works with other applications through Apple events (AppleScript, Send via Mail and the like).' % nm)
    p.setdefault('NSBonjourServices', ['_afpovertcp._tcp', '_smb._tcp', '_nfs._tcp', '_webdav._tcp', '_webdavs._tcp', '_ftp._tcp', '_rfb._tcp', '_adisk._tcp', '_odisk._tcp', '_device-info._tcp', '_ipp._tcp', '_printer._tcp', '_pdl-datastream._tcp', '_http._tcp'])
    s = os.path.join(app, 'Contents', 'MacOS', CFM_STUB)
    open(s, 'wb').write(stub_file(stub)); os.chmod(s, X755)
    plistlib.writePlist(p, pl_path)
    # CFBundle finds a CFM app's resources (its 'cfrg' fragment list above all) as
    # Resources/<CFBundleExecutable>.rsrc: give the stub's name the original file
    rs = os.path.join(app, 'Contents', 'Resources', os.path.basename(exe) + '.rsrc')
    ln = os.path.join(app, 'Contents', 'Resources', CFM_STUB + '.rsrc')
    if os.path.exists(rs) and not os.path.lexists(ln): os.symlink(os.path.basename(rs), ln)
    csig = os.path.join(app, 'Contents', '_CodeSignature')
    csig_bak = os.path.join(app, 'Contents', 'Resources', 'behistun-original-CodeSignature')
    if os.path.isdir(csig):
        if not os.path.exists(csig_bak): shutil.copytree(csig, csig_bak)
        shutil.rmtree(csig)
    env = os.path.join(app, 'Contents', 'Resources', 'behistun.env')
    if not os.path.exists(env): open(env, 'w').write('export OAH_GTB=1\n')
    refresh(app)
    print('%s: patched (Carbon CFM app + native launcher)' % app)
    return 0

def stub_file(stub):
    """the CFM launcher file: the one slice as is, or a fat file of them"""
    return stub[0][2] if len(stub) == 1 else fat(stub)

def update_stub(app):
    """An app that is already patched: bring its native launcher up to date (the PowerPC code
    and the backups are left alone). Returns 0 either way."""
    stub = native_stub()
    if not stub: return 0
    cfm = os.path.join(app, 'Contents', 'MacOS', CFM_STUB)
    if os.path.exists(os.path.join(app, *PLIST_BACKUP)) and os.path.exists(cfm):
        if open(cfm, 'rb').read() == stub_file(stub): print('%s: already patched' % app); return 0
        tmp = cfm + '.behistun-new'
        open(tmp, 'wb').write(stub_file(stub)); os.chmod(tmp, X755); os.rename(tmp, cfm)
    else:
        exe = info(app)
        sl = slices(open(exe, 'rb').read())
        cur = [x for x in (sl or []) if x[0] in NATIVE]
        if not sl or (cur and [(x[0], x[2]) for x in cur] == [(x[0], x[2]) for x in stub] and all(x[3] >= 14 for x in cur if x[0] == CPU_ARM64)): print('%s: already patched' % app); return 0
        new = fat([x for x in sl if x[0] in (CPU_PPC, CPU_PPC64)] + stub)
        tmp = exe + '.behistun-new'
        open(tmp, 'wb').write(new); os.chmod(tmp, X755); os.rename(tmp, exe)
    refresh(app)
    print('%s: already patched; native launcher updated' % app)
    return 0

def cfm_patch_lost(app):
    """A CFM app with the backup but whose Info(-macos).plist no longer names the launcher: the app
    was installed or updated over (AppleWorks 6.2.9's VISE installer rewrites Info-macos.plist), and
    macOS would try to open the PEF itself. The new plist becomes the backup; the app is patched again."""
    if not os.path.exists(os.path.join(app, *PLIST_BACKUP)): return False
    try: return read_plist(app).get('CFBundleExecutable') != CFM_STUB
    except Exception: return False

def patch(app):
    if cfm_patch_lost(app):
        print('%s: installed over since it was patched; patching the new copy' % app)
        os.remove(os.path.join(app, *PLIST_BACKUP))
    if os.path.exists(os.path.join(app, *PLIST_BACKUP)): return update_stub(app)
    exe = info(app)
    data = open(exe, 'rb').read()
    if data[:8] == JOY: return patch_cfm(app, exe)
    sl = slices(data)
    if not sl: print('%s: executable is not Mach-O' % app); return 2
    cts = [s[0] for s in sl]
    if os.path.exists(backup_path(app)) and (CPU_X64 in cts or CPU_ARM64 in cts): return update_stub(app)
    if CPU_X64 in cts or CPU_ARM64 in cts:
        print('%s: already has native code (%s); nothing to do' % (app, cts)); return 2
    if CPU_PPC not in cts and CPU_PPC64 not in cts: print('%s: no PowerPC code' % app); return 2
    stub = native_stub()
    if not stub: print('no native stub in %s' % STUB); return 1
    if not os.path.isdir(os.path.dirname(backup_path(app))): os.makedirs(os.path.dirname(backup_path(app)))   # bundles without Resources
    if not os.path.exists(backup_path(app)): shutil.copy2(exe, backup_path(app))
    new = fat([s for s in sl if s[0] in (CPU_PPC, CPU_PPC64)] + stub)
    tmp = exe + '.behistun-new'
    open(tmp, 'wb').write(new); os.chmod(tmp, X755); os.rename(tmp, exe)
    env = os.path.join(app, 'Contents', 'Resources', 'behistun.env')
    if not os.path.exists(env): open(env, 'w').write('export OAH_GTB=1\n')
    refresh(app)
    print('%s: patched (PowerPC + native launcher)' % app)
    return 0

def restore_signature(app):
    csig_bak = os.path.join(app, 'Contents', 'Resources', 'behistun-original-CodeSignature')
    csig = os.path.join(app, 'Contents', '_CodeSignature')
    if os.path.isdir(csig_bak) and not os.path.exists(csig):
        shutil.move(csig_bak, csig)

def unpatch(app):
    pb = os.path.join(app, *PLIST_BACKUP)
    if os.path.exists(pb):                                   # CFM app patched by patch_cfm
        shutil.copy2(pb, plist_path(app)); os.remove(pb)
        for f in ('Contents/MacOS/' + CFM_STUB, 'Contents/Resources/' + CFM_STUB + '.rsrc', 'Contents/Resources/behistun.env'):
            try: os.remove(os.path.join(app, f))
            except OSError: pass
        restore_signature(app)
        refresh(app)
        print('%s: restored' % app)
        return 0
    exe = info(app); b = backup_path(app)
    if not os.path.exists(b): print('%s: not patched' % app); return 2
    shutil.copy2(b, exe); os.remove(b)
    try: os.remove(os.path.join(app, 'Contents/Resources/behistun.env'))
    except OSError: pass
    restore_signature(app)
    refresh(app)
    print('%s: restored' % app)
    return 0

def check(app):
    if os.path.exists(os.path.join(app, *PLIST_BACKUP)) and not cfm_patch_lost(app): print('patched'); return 0
    exe = info(app); data = open(exe, 'rb').read(4096 * 4)
    if data[:8] == JOY: print('cfm'); return 0
    full = open(exe, 'rb').read(); sl = slices(full) or []
    cts = [s[0] for s in sl]
    if os.path.exists(backup_path(app)): print('patched')
    elif (CPU_PPC in cts or CPU_PPC64 in cts) and CPU_X86 not in cts and CPU_X64 not in cts: print('ppc')
    elif CPU_PPC in cts or CPU_PPC64 in cts: print('universal')
    else: print('native')
    return 0

if __name__ == '__main__':
    args = sys.argv[1:]; mode = patch
    if args and args[0] == '--unpatch': mode = unpatch; args = args[1:]
    elif args and args[0] == '--check': mode = check; args = args[1:]
    rc = 0
    for a in args: rc = max(rc, mode(a.rstrip('/')))
    sys.exit(rc)
