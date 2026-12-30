#!/usr/bin/env python
# mpkg_install.py - install a bundle-style metapackage (.mpkg folder: iLife '09, iWork '09) the way
# Snow Leopard's Installer would choose by default, one component at a time through Behistun's
# installer shim (macOS 27's Installer refuses every bundle-style package).
#
# The distribution's choices are decided with its own JavaScript (run by osascript -l JavaScript)
# against a Snow Leopard PowerPC Mac as Behistun presents one: Mac OS X 10.6.8 on a G4 (AltiVec, no
# 64-bit), this Mac's files. installation-check and volume-check are run too; a Fatal result stops.
# Older metapackages without a distribution (IFPkgFlagPackageList) install their listed packages.
#
# usage: mpkg_install.py METAPACKAGE [--dry-run] [--target /]      (run as root to install)
# Runs on Python 2.6 (rpython) and 3.
import os, sys, re, json, subprocess, tempfile
import xml.etree.ElementTree as ET
try: from urllib import unquote
except ImportError: from urllib.parse import unquote

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
if not os.path.isdir(os.path.join(ROOT, 'System')) and os.path.isdir('/Library/Behistun/System'): ROOT = '/Library/Behistun'   # (run from the source tree)
# the system a package sees and adds to: Snow Leopard's, or Leopard's if only that subsystem is installed
LEO = not os.path.isdir(os.path.join(ROOT, 'System')) and os.path.isdir(os.path.join(ROOT, 'Leopard', 'System'))
GUEST = LEO and os.path.join(ROOT, 'Leopard') or ROOT
SHIM = os.path.join(ROOT, 'native', 'installer-shim')

SYSCTL = {   # a Snow Leopard Rosetta process on a PowerPC-presenting Mac
    'hw.byteorder': 4321, 'hw.vectorunit': 1, 'hw.optional.altivec': 1, 'hw.optional.64bitops': 0,
    'hw.cputype': 18, 'hw.cpusubtype': 10, 'hw.ncpu': 2, 'hw.memsize': 4294967296,
    'hw.cpufrequency': 2000000000, 'hw.cpufrequency_max': 2000000000, 'hw.busfrequency': 800000000,
    'hw.physmem': 2147483648, 'hw.machine': 'Power Macintosh', 'hw.model': 'PowerMac',
    'kern.osrelease': LEO and '9.8.0' or '10.8.0', 'kern.ostype': 'Darwin', 'hw.l2cachesize': 4194304,
}

JS_PRELUDE = r'''
ObjC.import('Foundation');
function __fm() { return $.NSFileManager.defaultManager; }
var __GUEST = %(guest)s;
/* the system's own files as a PowerPC program sees them under Behistun: Snow Leopard's, from the 10.6 tree
   (QuickTime 7.6.6, not this Mac's) */
function __gp(p) {
    p = String(p).replace(/\/\/+/g, '/');
    if (/^\/(System|usr|bin|sbin)\//.test(p)) { var g = __GUEST + p; if (__fm().fileExistsAtPath(g)) return g; }
    return p;
}
function __exists(p) { try { return !!__fm().fileExistsAtPath(__gp(p)); } catch (e) { return false; } }
function __plist(p) { try { var d = $.NSDictionary.dictionaryWithContentsOfFile(__gp(p)); return (d && !d.isNil()) ? ObjC.deepUnwrap(d) : null; } catch (e) { return null; } }
function __cmpv(a, b) {
    a = String(a || '').split('.'); b = String(b || '').split('.');
    for (var i = 0; i < Math.max(a.length, b.length); i++) {
        var x = parseInt(a[i] || '0', 10) || 0, y = parseInt(b[i] || '0', 10) || 0;
        if (x < y) return -1; if (x > y) return 1;
    }
    return 0;
}
var __SYSCTL = %(sysctl)s;
var __TARGET = %(target)s;
var system = {
    version: { ProductVersion: '%(osv)s', ProductBuildVersion: '%(osb)s', ProductName: 'Mac OS X' },
    compareVersions: __cmpv,
    sysctl: function (n) { return (n in __SYSCTL) ? __SYSCTL[n] : null; },
    gestalt: function (s) { if (s == 'sysa') return 2; if (s == 'cput') return 0x10c; return null; },
    files: {
        fileExistsAtPath: __exists,
        bundleAtPath: function (p) { var i = __plist(p + '/Contents/Info.plist') || __plist(p + '/Resources/Info.plist') || __plist(p + '/Versions/A/Resources/Info.plist'); return i; },
        plistAtPath: __plist,
        bundleAtPathForIdentifier: function () { return null; },
    },
    localizedString: function (k) { return k; },
    localizedStringWithFormat: function (k) { return k; },
    localizedStandardStringWithFormat: function (k) { return k; },
    log: function () {},
    run: function () { return 1; },
    runOnce: function () { return 1; },
    ioregistry: { fromPath: function () { return null; }, matchingClass: function () { return []; },
                  matchingName: function () { return []; }, matchingProperty: function () { return []; } },
    defaults: function () { return null; },
    env: {},
    users: { loggedInUserCount: function () { return 1; } },
    applications: { fromPID: function () { return null; }, all: function () { return []; } },
};
var __target = {
    mountpoint: __TARGET, systemVersion: { ProductVersion: '%(osv)s' }, availableKilobytes: %(freek)s,
    receiptForIdentifier: function (id) {
        var r = __plist(__TARGET.replace(/\/$/, '') + '/Library/Receipts/' + id + '.pkg/Contents/Info.plist');
        return r;
    },
};
var my = { result: { type: '', title: '', message: '' }, choice: {}, target: __target };
var choices = {};
'''

JS_EVAL = r'''
var __out = { choices: {}, checks: {} };
function __ev(expr, dflt) {
    if (expr === null || expr === undefined) return dflt;
    try { var v = eval(expr); return (v === undefined) ? dflt : !!v; }
    catch (e) { return dflt; }
}
var __C = %(choices)s;
for (var i = 0; i < __C.length; i++) choices[__C[i].id] = { selected: true, enabled: true, visible: true, title: __C[i].title };
for (var pass = 0; pass < 3; pass++) {
    for (var i = 0; i < __C.length; i++) {
        var c = __C[i];
        my.choice = choices[c.id];
        var s = (c.selected !== null) ? __ev(c.selected, true) : __ev(c.start_selected, true);
        var en = __ev(c.enabled, true);
        choices[c.id].selected = s; choices[c.id].enabled = en;
    }
}
for (var k in choices) __out.choices[k] = { selected: choices[k].selected, enabled: choices[k].enabled };
var __checks = %(checks)s;
for (var k in __checks) {
    my.result = { type: '', title: '', message: '' };
    var ok = __ev(__checks[k], true);
    __out.checks[k] = { ok: ok, type: String(my.result.type || ''), title: String(my.result.title || ''), message: String(my.result.message || '') };
}
JSON.stringify(__out);
'''

def find_dist(mpkg):
    c = os.path.join(mpkg, 'Contents')
    for n in sorted(os.listdir(c)) if os.path.isdir(c) else []:
        if n.endswith('.dist'): return os.path.join(c, n)
    for sub in ('Resources', 'Resources/English.lproj'):
        d = os.path.join(c, sub)
        if os.path.isdir(d):
            for n in sorted(os.listdir(d)):
                if n.endswith('.dist'): return os.path.join(d, n)
    return None

def resolve(mpkg, ref):
    ref = unquote(ref.strip())
    cands = []
    if ref.startswith('file:'):
        r = ref[5:]
        if r.startswith('//'): r = r[2:]
        cands.append(r if r.startswith('/') else os.path.join(mpkg, r))
    elif ref.startswith('#'):
        n = ref[1:]
        cands += [os.path.join(mpkg, 'Contents', 'Packages', n), os.path.join(mpkg, 'Contents', 'Installers', n),
                  os.path.join(mpkg, 'Contents', 'Resources', n), os.path.join(os.path.dirname(mpkg), n)]
    else:
        cands += [os.path.join(mpkg, ref), os.path.join(mpkg, 'Contents', 'Packages', ref), os.path.join(os.path.dirname(mpkg), ref)]
    for p in cands:
        p = os.path.normpath(p)
        if os.path.exists(p): return p
    return None

def plan_from_dist(mpkg, dist, target):
    tree = ET.parse(dist); root = tree.getroot()
    scripts = '\n'.join((s.text or '') for s in root.findall('script'))
    refpath = {}
    for pr in (root.iter('pkg-ref') if hasattr(root, 'iter') else root.getiterator('pkg-ref')):
        if pr.text and pr.text.strip() and pr.get('id'): refpath[pr.get('id')] = pr.text.strip()
    chs = []
    for ch in root.findall('choice'):
        chs.append({ 'id': ch.get('id'), 'title': ch.get('title') or ch.get('id'),
                     'selected': ch.get('selected'), 'start_selected': ch.get('start_selected'),
                     'enabled': ch.get('enabled'),
                     'pkgs': [pr.get('id') for pr in ch.findall('pkg-ref')] })
    checks = {}
    ic = root.find('installation-check'); vc = root.find('volume-check')
    if ic is not None and ic.get('script'): checks['installation-check'] = ic.get('script')
    if vc is not None and vc.get('script'): checks['volume-check'] = vc.get('script')
    st = os.statvfs(target)
    # (distributions compare it with byte counts - iWork '09's "1.2 GB" check is 1073741824 * 1.2 -
    # and passed on real Macs: the free space in bytes, as 10.6's Installer evidently gave)
    freek = st.f_bavail * st.f_frsize
    js = (JS_PRELUDE % { 'sysctl': json.dumps(SYSCTL), 'target': json.dumps(target), 'guest': json.dumps(GUEST), 'osv': LEO and '10.5.8' or '10.6.8', 'osb': LEO and '9L31a' or '10K549', 'freek': freek }) + scripts + \
         (JS_EVAL % { 'choices': json.dumps([dict((k, c[k]) for k in ('id', 'title', 'selected', 'start_selected', 'enabled')) for c in chs]),
                      'checks': json.dumps(checks) })
    fd, jf = tempfile.mkstemp(suffix='.js'); os.write(fd, js.encode('utf-8')); os.close(fd)
    try:
        p = subprocess.Popen(['/usr/bin/osascript', '-l', 'JavaScript', jf], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        out, err = p.communicate()
    finally:
        os.unlink(jf)
    try: res = json.loads(out.decode('utf-8').strip())
    except Exception:
        sys.stderr.write('mpkg_install: the distribution script did not run: %s\n' % err.decode('utf-8', 'replace')[:2000])
        return None, None
    # the outline gives the order
    order = []
    ol = root.find('choices-outline')
    def walk(e):
        for l in e.findall('line'):
            order.append(l.get('choice')); walk(l)
    if ol is not None: walk(ol)
    for c in chs:
        if c['id'] not in order: order.append(c['id'])
    byid = dict((c['id'], c) for c in chs)
    loc = {}
    for lp in ('Contents/Resources/English.lproj/Localizable.strings', 'Contents/Resources/en.lproj/Localizable.strings'):
        f = os.path.join(mpkg, lp)
        if os.path.exists(f):
            out = subprocess.Popen(['/usr/bin/plutil', '-convert', 'json', '-o', '-', f], stdout=subprocess.PIPE).communicate()[0]
            try: loc = json.loads(out.decode('utf-8'))
            except Exception: loc = {}
            break
    for c in chs: c['title'] = loc.get(c['title'], c['title'])
    pkgs, seen, summary = [], set(), []
    for cid in order:
        c = byid.get(cid)
        if not c: continue
        sel = res['choices'].get(cid, {}).get('selected', True)
        summary.append((c['title'], sel, len(c['pkgs'])))
        if not sel: continue
        for pid in c['pkgs']:
            if pid in seen or pid not in refpath: continue
            seen.add(pid)
            path = resolve(mpkg, refpath[pid])
            pkgs.append((pid, path))
    return pkgs, (res.get('checks', {}), summary)

def plan_from_list(mpkg):
    """10.2-10.4 metapackage: Info.plist IFPkgFlagPackageList [{IFPkgFlagPackageLocation, IFPkgFlagPackageSelection}]"""
    import plistlib
    info = os.path.join(mpkg, 'Contents', 'Info.plist')
    try: d = plistlib.readPlist(info)
    except Exception:
        out = subprocess.Popen(['plutil', '-convert', 'xml1', '-o', '-', info], stdout=subprocess.PIPE).communicate()[0]
        d = plistlib.loads(out.encode('utf-8') if isinstance(out, str) else out) if hasattr(plistlib, 'loads') else plistlib.readPlistFromString(out)
    comp = d.get('IFPkgFlagComponentDirectory', 'Contents/Packages')
    pkgs = []
    for e in d.get('IFPkgFlagPackageList', []):
        if e.get('IFPkgFlagPackageSelection', 'selected') == 'unselected': continue
        loc = e.get('IFPkgFlagPackageLocation')
        if not loc: continue
        p = os.path.normpath(os.path.join(mpkg, comp, loc))
        if not os.path.exists(p): p = os.path.normpath(os.path.join(mpkg, 'Contents', loc))
        pkgs.append((loc, p if os.path.exists(p) else None))
    return pkgs

def expand(pkgs, depth=0):
    """a component that is itself a metapackage is expanded in place"""
    out = []
    for pid, path in pkgs:
        if path and path.endswith('.mpkg') and depth < 4:
            sub, _ = plan(path, '/')
            out += expand(sub or [], depth + 1)
        else: out.append((pid, path))
    return out

def plan(mpkg, target):
    dist = find_dist(mpkg)
    if dist: return plan_from_dist(mpkg, dist, target)
    lst = plan_from_list(mpkg)
    if not lst and (os.path.exists(os.path.join(mpkg, 'Contents', 'Archive.pax.gz')) or os.path.exists(os.path.join(mpkg, 'Contents', 'Archive.pax'))):
        lst = [(os.path.basename(mpkg), mpkg)]            # a single bundle package
    return lst, ({}, [])

def main():
    args = sys.argv[1:]
    dry = '--dry-run' in args
    target = '/'
    if '--target' in args: target = args[args.index('--target') + 1]
    mp = [a for a in args if not a.startswith('--') and a != target]
    if not mp: print(__doc__ if __doc__ else 'usage: mpkg_install.py METAPACKAGE [--dry-run]'); return 2
    mpkg = os.path.abspath(mp[0].rstrip('/'))
    name = os.path.basename(mpkg)
    pkgs, info = plan(mpkg, target)
    if pkgs is None: return 1
    checks, summary = info
    for k, r in sorted(checks.items()):
        if not r.get('ok', True) and (r.get('type') or r.get('message')):
            print('%s: %s %s - %s' % (k, r.get('type') or 'note', r.get('title'), r.get('message')))
            if (r.get('type') or '').lower() == 'fatal':
                print('%s cannot be installed here (the package said so).' % name); return 3
    print('%s - components:' % name)
    for t, s, n in summary:
        if n: print('  [%s] %s' % ('x' if s else ' ', t))
    pkgs = expand(pkgs)
    missing = [p for p, path in pkgs if not path]
    for p in missing: print('  (not found on the disc: %s)' % p)
    pkgs = [(p, path) for p, path in pkgs if path]
    print('%d package(s) to install:' % len(pkgs))
    for p, path in pkgs: print('  %s' % os.path.basename(path))
    if dry: return 0
    if os.geteuid() != 0: print('run as root to install'); return 1
    failed = []
    for i, (pid, path) in enumerate(pkgs):
        print('==> (%d/%d) %s' % (i + 1, len(pkgs), os.path.basename(path))); sys.stdout.flush()
        env = dict(os.environ); env['OAH_PKG_EMULATE'] = '1'
        rc = subprocess.call(['/bin/bash', SHIM, '-verboseR', '-pkg', path, '-target', target], env=env)
        if rc != 0: failed.append(os.path.basename(path)); print('    failed (%d)' % rc)
    if failed: print('Done, with failures: %s' % ', '.join(failed)); return 1
    print('%s: the install was successful.' % name)
    return 0

if __name__ == '__main__':
    sys.exit(main())
