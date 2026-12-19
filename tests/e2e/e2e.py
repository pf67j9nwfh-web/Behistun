#!/usr/bin/env python3
"""e2e.py - end-to-end tests that use PowerPC apps the way a person does, and check what a person would
notice: the picture (black or frozen video, garbled or missing drawing, how fast a transition runs), the
sound (silent, too fast), the pointer, menus, dialogs, hangs and crashes.

A scenario (tests/e2e/apps/NAME.py) is a function run(t) that drives one app through a Test object t:

    def run(t):
        app = t.launch('Kid Pix Deluxe 4')           # opens it the way the user does; waits for a window
        t.click_text('OK', timeout=20)                # finds the words on screen (OCR) and clicks them
        f = t.film(app.main(), 5, 'intro')            # records 5 s of the window
        t.check('intro plays', f.changed > 10 and f.black_ratio < 0.5, f)
        a = t.audio(5)                                # what ppcx played in the last 5 s
        t.check('music plays', a.rms('au') > 0.005, a)

The app runs with PPCX_E2E_DIR set, so ppcx writes what the tests read: an event heartbeat (hangs), the
sound it played (level, guest rate - tempo) and OpenGL frame counts (translator/src/e2e.c).
Every step's screenshot and every check end up in ~/Library/Logs/Behistun/E2E/RUN/report.html.

Pictures and input go through probe (tests/e2e/probe.m, built on first use). It also builds on Mac OS X
10.6, so the same measurements can be taken on the reference Snow Leopard Mac.
"""
import os, sys, time, re, json, subprocess, html, shutil, glob, struct

HERE = os.path.dirname(os.path.abspath(__file__))
HOME = os.path.expanduser('~')
PROBE_SRC = os.path.join(HERE, 'probe.m')
PROBE = os.path.join(HOME, 'Library/Caches/Behistun/e2eprobe')
AUDIOMATCH = os.path.join(HOME, 'Library/Caches/Behistun/audiomatch')
REPIDX = os.path.join(HOME, 'Library/Logs/Behistun/Reports/index.txt')
LOGROOT = os.path.join(HOME, 'Library/Logs/Behistun/E2E')
E2E_FLAG = os.path.join(HOME, 'Library/Caches/Behistun/e2e-dir')


class Fail(Exception):
    """A step that cannot go on (no window, the text never appeared): the scenario stops, the app is closed."""


# ---------------------------------------------------------------------------------------------- probe
class Probe(object):
    def __init__(self):
        if not os.path.exists(PROBE) or os.path.getmtime(PROBE) < os.path.getmtime(PROBE_SRC):
            os.makedirs(os.path.dirname(PROBE), exist_ok=True)
            subprocess.check_call(['clang', '-arch', 'arm64', '-O2', '-Wno-deprecated-declarations', '-framework', 'Cocoa',
                                   '-framework', 'ApplicationServices', '-framework', 'Vision', '-o', PROBE, PROBE_SRC])
        self.p = subprocess.Popen([PROBE, 'serve'], stdin=subprocess.PIPE, stdout=subprocess.PIPE, universal_newlines=True, bufsize=1)

    def close(self):
        """end the server (each scenario had one left running: with several scenarios in a run, the idle ones kept
        the screen capture service busy - replayd at 140% CPU - and the later scenarios ran slow)"""
        try: self.p.stdin.close(); self.p.wait(5)
        except Exception:
            try: self.p.kill()
            except Exception: pass

    def __call__(self, *args, **kw):
        multi = kw.get('multi', False)
        self.p.stdin.write('\t'.join(str(a) for a in args) + '\n'); self.p.stdin.flush()
        if not multi:
            r = self.p.stdout.readline().rstrip('\n')
            if r.startswith('error'): raise Fail('probe %s: %s' % (args[0], r))
            return r
        lines = []
        while True:
            r = self.p.stdout.readline()
            if not r: break
            r = r.rstrip('\n')
            if r == '.': break
            if r.startswith('error'): raise Fail('probe %s: %s' % (args[0], r))
            lines.append(r)
        return lines


# ---------------------------------------------------------------------------------------------- data
class Win(object):
    def __init__(self, line):
        head, _, self.name = line.partition('|')
        f = head.split()
        self.wid, self.x, self.y, self.w, self.h, self.layer, self.onscreen = [int(v) for v in f[:7]]
        self.alpha = float(f[7])

    def __repr__(self): return 'Win(%d %dx%d at %d,%d layer %d%s %r)' % (self.wid, self.w, self.h, self.x, self.y, self.layer, '' if self.onscreen else ' offscreen', self.name)
    @property
    def center(self): return (self.x + self.w // 2, self.y + self.h // 2)


class Text(object):
    def __init__(self, line):
        head, _, self.text = line.partition('|')
        f = head.split()
        self.kind = f[0]; self.x, self.y, self.w, self.h = [int(v) for v in f[1:5]]; self.conf = float(f[5])

    @property
    def center(self): return (self.x + self.w // 2, self.y + self.h // 2)
    def __repr__(self): return 'Text(%r at %d,%d)' % (self.text, self.x, self.y)


class Film(object):
    """What film() saw: per-frame luma / black / diff, and a summary."""
    def __init__(self, summary, d):
        self.dir = d
        kv = summary.split()
        self.s = dict((kv[i], float(kv[i + 1])) for i in range(0, len(kv) - 1, 2))
        self.frames = []
        for l in open(os.path.join(d, 'frames.tsv')).readlines()[1:]:
            t, luma, black, white, colors, diff, h = l.split('\t')
            self.frames.append(dict(t=float(t), luma=float(luma), black=float(black), white=float(white), colors=int(colors), diff=float(diff), hash=h.strip()))
        self.keyframes = sorted(glob.glob(os.path.join(d, 'f*.png')))

    n = property(lambda s: len(s.frames))
    changed = property(lambda s: int(s.s.get('changed', 0)))
    black_ratio = property(lambda s: s.s.get('black', 0) / max(1, s.n))
    longest_still = property(lambda s: s.s.get('longest_still', 0))

    def change_rate(self, thresh=1.0):
        """frames per second in which the picture changed (an animation's visible frame rate)"""
        if self.n < 2: return 0.0
        dur = self.frames[-1]['t'] - self.frames[0]['t']
        return sum(1 for f in self.frames[1:] if f['diff'] > thresh) / max(dur, 0.001)

    def spans(self, thresh=1.0, gap=0.4):
        """(start, end) times of runs of change: a transition is a span between two still pictures"""
        out, cur = [], None
        for f in self.frames[1:]:
            if f['diff'] > thresh:
                if cur and f['t'] - cur[1] <= gap: cur[1] = f['t']
                else:
                    if cur: out.append(tuple(cur))
                    cur = [f['t'], f['t']]
        if cur: out.append(tuple(cur))
        return out

    def __repr__(self):
        return 'film %d frames, %d changed (%.1f/s), black %.0f%%, longest still %.1fs, keyframes %d' % (
            self.n, self.changed, self.change_rate(), 100 * self.black_ratio, self.longest_still, len(self.keyframes))


class Audio(object):
    """audio-PID.tsv rows (one a second per source) between two times."""
    def __init__(self, rows):
        self.rows = rows

    def of(self, src): return [r for r in self.rows if r['src'] == src]
    def seconds(self, src=None): return len([r for r in self.rows if src in (None, r['src']) and r['frames'] > 0])

    def rms(self, src=None):
        rs = [r for r in self.rows if src in (None, r['src']) and r['frames'] > 0]
        return max([r['rms'] for r in rs] or [0.0])

    def tempo(self, src='au'):
        """guest frames taken per second / the guest's own rate: 1.0 is right; 1.3 is music 30% too fast"""
        rs = [r for r in self.of(src) if r['guest_rate'] > 0 and r['guest_frames'] > 0]
        if len(rs) < 2: return None
        rs = rs[1:]   # (the first second is partial)
        return sum(r['guest_frames'] for r in rs) / float(len(rs)) / rs[-1]['guest_rate']

    def __repr__(self):
        parts = []
        for src in ('au', 'snd'):
            rs = self.of(src)
            if rs: parts.append('%s: %d s, rms max %.4f, tempo %s' % (src, self.seconds(src), self.rms(src), ('%.2f' % self.tempo(src)) if self.tempo(src) else '-'))
        return 'audio ' + ('; '.join(parts) if parts else 'none')


# ---------------------------------------------------------------------------------------------- apps
def find_bundle(name):
    """The app the way the user opens it: a Behistun launcher, else the app (patched, or bare)."""
    if name.startswith('/'): return name
    for d in ('/Applications/Behistun', HOME + '/Applications/Behistun'):
        p = os.path.join(d, name + '.app')
        if os.path.isdir(p): return p
    # (E2E_PPCAPPS: override the PowerPC apps folder to search)
    for d in ('/Applications', HOME + '/Applications', os.environ.get('E2E_PPCAPPS') or HOME + '/PPCApps'):
        for r, ds, fs in os.walk(d):
            if r.count(os.sep) - d.count(os.sep) > 2: del ds[:]; continue
            if name + '.app' in ds: return os.path.join(r, name + '.app')
    raise Fail('no app named %s' % name)


def is_bare(bundle):
    c = bundle + '/Contents'
    if os.path.exists(c + '/MacOS/launcher.sh'): return False
    if any(os.path.exists(c + '/Resources/' + n) for n in ('behistun-original-executable', 'behistun-original-Info.plist')): return False
    return True


def guest_of(bundle):
    try:
        g = subprocess.run(['/usr/libexec/PlistBuddy', '-c', 'Print :BehistunGuestApp', bundle + '/Contents/Info.plist'],
                           capture_output=True, text=True).stdout.strip()
        if g.startswith('/'): return g
    except Exception: pass
    return bundle


def procs():
    """{pid: (start time, args)} of ppcx-run processes"""
    out = subprocess.run(['ps', '-axo', 'pid=,lstart=,args='], capture_output=True, text=True).stdout
    r = {}
    for l in out.splitlines():
        m = re.match(r'\s*(\d+)\s+(\w+ \w+\s+\d+ [\d:]+ \d+)\s+(.*)', l)
        if m and ('ppcx' in m.group(3) or 'Caches/ppcx/apps' in m.group(3)):
            r[int(m.group(1))] = (time.mktime(time.strptime(m.group(2), '%a %b %d %H:%M:%S %Y')), m.group(3))
    return r


class App(object):
    def __init__(self, t, name, bundle, guest, pid):
        self.t, self.name, self.bundle, self.guest, self.pid = t, name, bundle, guest, pid

    def alive(self):
        try: os.kill(self.pid, 0); return True
        except OSError: pass
        # the process found first may hand over to another: behistun on a bare bundle runs the app as a new
        # ppcx (Vue 5: .Vue5.app/Contents/MacOS/Vue5); follow it
        stem = os.path.basename(self.guest.rstrip('/'))[:-4]
        for p, (st, a) in procs().items():
            if p != self.pid and st >= getattr(self, 't0', 0) and ('/%s.app/' % stem in a or '/.%s.app/' % stem in a or a.rstrip().endswith('/' + stem)):
                self.t.log('%s is now pid %d (pid %d ended)' % (self.name, p, self.pid))
                self.pid = p
                return True
        return False

    def windows(self, min_w=60, min_h=40, onscreen=True):
        self.alive()   # (follows a hand-over)
        ws = [Win(l) for l in self.t.probe('windows', self.pid, multi=True)]
        if not ws:   # (the process found first may still wait while another one, the app, has the windows)
            stem = os.path.basename(self.guest.rstrip('/'))[:-4]
            for p, (st, a) in procs().items():
                if p != self.pid and st >= getattr(self, 't0', 0) and ('/%s.app/' % stem in a or '/.%s.app/' % stem in a):
                    w2 = [Win(l) for l in self.t.probe('windows', p, multi=True)]
                    if w2:
                        self.t.log('%s: the windows are pid %d\'s (not %d)' % (self.name, p, self.pid))
                        self.pid, ws = p, w2
                        break
        return [w for w in ws if w.w >= min_w and w.h >= min_h and (w.onscreen or not onscreen) and w.alpha > 0]

    def main(self, timeout=30, min_w=200, min_h=150):
        """the largest ordinary window, waiting for one"""
        end = time.time() + timeout
        while True:
            # ordinary windows, and a full-screen game's (it sits at the shielding level); not ppcx's menu-bar strips
            ws = [w for w in self.windows(min_w, min_h) if not (w.h <= 40 and w.y <= 0)]
            # a named ordinary window first; else a full-screen game's own window, above the shield (whose
            # window fills the whole screen) - not the shield
            scr = self.t.screen()
            # a full-screen game: its window above the shield (2147483628) covers everything else of it
            top = [w for w in ws if w.layer > 2147483628 and not (w.w >= scr[0] and w.h >= scr[1])]
            if top: return max(top, key=lambda w: w.w * w.h)
            # (only the shield so far: the game's own window comes a moment later - Build-a-lot 4 put its shield up
            #  first and the scenario read the black shield for 120 s)
            shield_only = ws and all(w.layer >= 2147483628 and w.w >= scr[0] and w.h >= scr[1] for w in ws)
            if ws and not (shield_only and time.time() < end - 5):
                return max(ws, key=lambda w: (bool(w.name), w.layer < 20, not (w.w >= scr[0] and w.h >= scr[1]), w.layer >= 20 and w.layer, w.w * w.h))
            if not self.alive(): raise Fail('%s quit or crashed while waiting for its window' % self.name)
            if time.time() > end: raise Fail('%s: no window after %ds' % (self.name, timeout))
            time.sleep(0.5)

    def heartbeat(self):
        """(seconds since the guest last asked for an event, events asked for so far) or None"""
        p = os.path.join(self.t.dir, 'hb-%d' % self.pid)
        try:
            with open(p, 'rb') as f: ns, n = struct.unpack('<QQ', f.read(16))
        except (IOError, OSError, struct.error): return None
        up = time.clock_gettime_ns(time.CLOCK_UPTIME_RAW) if hasattr(time, 'CLOCK_UPTIME_RAW') else time.monotonic_ns()
        return ((up - ns) / 1e9, n)

    def responsive(self, timeout=3.0):
        """the app takes events again within timeout after a harmless pointer move over its window"""
        hb = self.heartbeat()
        if hb is None: return None
        w = self.windows()
        if w:
            x, y = max(w, key=lambda w: w.w * w.h).center
            self.t.probe('move', x + 1, y + 1)
        end = time.time() + timeout
        while time.time() < end:
            h2 = self.heartbeat()
            if h2 and (h2[1] > hb[1] or h2[0] < 0.5): return True
            time.sleep(0.1)
        return False

    def quit(self, timeout=15):
        if not self.alive(): return
        self.t.activate(self)
        self.t.key('q', 'c')
        end = time.time() + timeout
        while time.time() < end and self.alive():
            time.sleep(0.5)
            # "Save changes?" / "Are you sure?": Don't Save / Quit
            for word in ("Don't Save", 'Don’t Save', 'Quit', 'Discard'):
                try:
                    tx = self.t.find_text(word, timeout=0, quiet=True)
                    if tx: self.t.probe('click', *tx.center); break
                except Fail: pass
        if self.alive(): self.kill()

    def kill(self):
        for pid in [self.pid] + self.t.children(self):
            try: os.kill(pid, 9)
            except OSError: pass


# ---------------------------------------------------------------------------------------------- the test
class Test(object):
    def __init__(self, scenario, rundir):
        self.scenario = scenario
        self.dir = os.path.join(rundir, scenario)
        os.makedirs(self.dir, exist_ok=True)
        self.probe = Probe()
        self.results, self.steps, self.apps = [], [], []
        self.t0 = time.time()
        self.nrep0 = self._nreports()
        self.n = 0

    # -- logging
    def log(self, msg):
        line = '%6.1f  %s' % (time.time() - self.t0, msg)
        print('[%s] %s' % (self.scenario, line)); sys.stdout.flush()
        self.steps.append(dict(t=time.time() - self.t0, msg=msg))

    def shot(self, label, win=None, rect=None):
        """a picture for the report: a window, a screen rectangle, or the whole screen"""
        self.n += 1
        p = os.path.join(self.dir, '%03d-%s.png' % (self.n, re.sub(r'[^\w.-]+', '_', label)[:40]))
        try:
            if win is not None: self.probe('shot', win.wid, p)
            else:
                x, y, w, h = rect or ((0, 0) + self.screen())
                self.probe('shotrect', x, y, w, h, p)
        except Fail as e:
            self.log('(no picture: %s)' % e); return None
        self.steps.append(dict(t=time.time() - self.t0, msg=label, img=os.path.basename(p)))
        return p

    def check(self, name, ok, detail='', img=None, severity='fail'):
        """one thing a person would notice. ok None: could not be measured"""
        status = 'pass' if ok else ('n/a' if ok is None else severity)
        self.results.append(dict(name=name, status=status, detail=str(detail), img=img and os.path.basename(img)))
        self.log('%s %s  %s' % ({'pass': 'PASS', 'n/a': 'N/A ', 'fail': 'FAIL', 'warn': 'WARN'}[status], name, detail))
        return bool(ok)

    # -- apps
    def launch(self, name, args=(), env=None, timeout=60, wait_window=True):
        if env is None and os.environ.get('E2E_APPENV'):   # E2E_APPENV="PPCX_CGSTRACE=1,PPCX_AUTRACE=1": for the app
            # (a comma starts the next variable only before NAME=, so a value can hold commas: PPCX_HOOKLOG=a:b,c:d)
            env = dict(kv.split('=', 1) for kv in re.split(r',(?=[A-Z_0-9]+=)', os.environ['E2E_APPENV']) if '=' in kv)
        bundle = find_bundle(name)
        guest = guest_of(bundle)
        before = set(procs())
        t0 = time.time() - 2
        # ppcx reads the test's folder from e2e-dir (an app opened by Launch Services gets no environment)
        with open(E2E_FLAG, 'w') as f: f.write(self.dir + '\n')
        if env:   # for a process Launch Services starts (no environment from here): ppcx reads these from the test's
                  # folder, and its stderr goes to app-PID.log there
            with open(os.path.join(self.dir, 'appenv'), 'w') as f:
                f.write(''.join('%s=%s\n' % kv for kv in env.items()))
        if is_bare(bundle):   # a PowerPC bundle that is neither patched nor a launcher: the Launcher's Open runs it so
            self.log('behistun %s' % bundle)
            e = dict(os.environ); e.update(env or {}); e['PPCX_E2E_DIR'] = self.dir
            subprocess.Popen(['/Library/Behistun/behistun', bundle] + list(args), env=e, stdout=open(os.path.join(self.dir, 'app.log'), 'a'),
                             stderr=subprocess.STDOUT, start_new_session=True)
        else:
            self.log('open %s' % bundle)
            subprocess.call(['open', bundle] + (['--args'] + list(args) if args else []))
        base = os.path.basename(guest.rstrip('/'))
        end = time.time() + timeout
        pid = 0
        while time.time() < end and not pid:
            for p, (st, a) in procs().items():
                if p in before or st < t0: continue
                stem = base[:-4] if base.endswith('.app') else base
                if base in a or os.path.basename(bundle) in a or ('LaunchCFMApp' in a and stem in a):   # (a CFM app runs as LaunchCFMApp APP)
                    if 'Contents/MacOS' in a or 'Caches/ppcx/apps' in a or a.rstrip().endswith('.app') or 'LaunchCFMApp' in a:
                        pid = p; break
            time.sleep(0.5)
        if not pid: raise Fail('%s did not start (no process after %ds)' % (name, timeout))
        app = App(self, name, bundle, guest, pid)
        app.t0 = t0
        self.apps.append(app)
        self.log('%s is pid %d' % (name, pid))
        if wait_window: app.main(timeout)
        return app

    def children(self, app):
        """other processes started from the app's bundle (helpers, its second copy)"""
        base = os.path.basename(app.guest.rstrip('/'))
        return [p for p, (st, a) in procs().items() if p != app.pid and (base + '/Contents/') in a]

    def activate(self, app):
        """bring an app to the front without clicking anything of the user's"""
        subprocess.call(['open', app.bundle])
        time.sleep(0.6)

    def front(self): return int(self.probe('front'))

    def screen(self):
        """(width, height) of the main display in points"""
        if not hasattr(self, '_screen'):
            self._screen = tuple(int(v) for v in self.probe('display').split()[:2])
        return self._screen

    # -- input
    def click(self, x, y, n=1): self.probe('click', int(x), int(y), n); time.sleep(0.25)
    def rclick(self, x, y): self.probe('rclick', int(x), int(y)); time.sleep(0.25)
    def move(self, x, y): self.probe('move', int(x), int(y))
    def drag(self, a, b, steps=20, ms=15): self.probe('drag', int(a[0]), int(a[1]), int(b[0]), int(b[1]), steps, ms); time.sleep(0.25)
    def scroll(self, dy, dx=0): self.probe('scroll', dy, dx); time.sleep(0.15)
    def type(self, text): self.probe('type', text)
    KEYS = dict(a=0, s=1, d=2, f=3, h=4, g=5, z=6, x=7, c=8, v=9, b=11, q=12, w=13, e=14, r=15, y=16, t=17, o=31, u=32,
                i=34, p=35, l=37, j=38, k=40, n=45, m=46, ret=36, tab=48, space=49, delete=51, esc=53,
                left=123, right=124, down=125, up=126, f1=122, f2=120)
    def key(self, k, flags=''): self.probe('key', self.KEYS.get(k, k), flags); time.sleep(0.2)

    # -- reading the screen
    def ocr(self, win=None, rect=None):
        if win is not None:
            try: return [Text(l) for l in self.probe('ocr', win.wid, multi=True)]
            except Fail as ex:
                # (a game that replaces its window - Build-a-lot 4 going full screen as it loads: the window's
                # place on the screen is read instead)
                if 'no image' not in str(ex): raise
                rect = (win.x, win.y, win.w, win.h)
        x, y, w, h = rect or ((0, 0) + self.screen())
        return [Text(l) for l in self.probe('ocr', '-', x, y, w, h, multi=True)]

    def find_text(self, text, win=None, rect=None, timeout=10, quiet=False, exact=False):
        """the first word or line on screen that matches text (case-insensitive; a regex if it starts with ^)"""
        pat = re.compile(text, re.I) if text.startswith('^') else None
        end = time.time() + timeout
        while True:
            found = []
            for tx in self.ocr(win, rect):
                if win is not None and tx.y < win.y + 22: continue   # (not the window's title)
                s = tx.text.strip()
                if pat: hit = pat.search(s)
                elif exact: hit = s.lower() == text.lower()
                else: hit = text.lower() in s.lower()
                if hit: found.append(tx)
            if found:
                # a word match over a line that only contains it
                found.sort(key=lambda tx: (tx.kind != 'w', len(tx.text)))
                return found[0]
            if time.time() >= end:
                if quiet: return None
                raise Fail('"%s" not on screen after %ds' % (text, timeout))
            time.sleep(0.5)

    def click_text(self, text, **kw):
        tx = self.find_text(text, **kw)
        self.log('click "%s" at %d,%d' % (tx.text, tx.center[0], tx.center[1]))
        self.click(*tx.center)
        return tx

    def menu(self, app, title, item=None, hold=False):
        """open a menu-bar menu by its title (and choose item). The bar is read with OCR, as a person reads it."""
        self.activate(app)
        tx = self.find_text(title, rect=(0, 0, self.screen()[0], 26), exact=True, timeout=5)
        self.click(*tx.center)
        time.sleep(0.4)
        if item is None: return tx
        it = self.find_text(item, rect=(tx.x - 20, 24, 420, 700), timeout=4)
        self.log('menu %s > %s' % (title, it.text))
        self.click(*it.center)
        return it

    def cursor(self):
        """(visible, image hash) of the pointer as the Mac draws it"""
        v, h, w, hh = self.probe('cursor').split()
        return int(v), h

    def film(self, win, secs, label, fps=20, rect=None):
        """a window's frames for secs (its own pixels), or a screen rectangle's (x, y, w, h: what is shown there)"""
        d = os.path.join(self.dir, 'film-%s' % re.sub(r'[^\w.-]+', '_', label))
        if os.path.isdir(d): shutil.rmtree(d)
        f = Film(self.probe('film', win.wid if rect is None else ','.join(str(int(v)) for v in rect), secs, fps, d), d)
        self.log('%s: %r' % (label, f))
        self.steps.append(dict(t=time.time() - self.t0, msg='film ' + label, film=os.path.basename(d),
                               frames=[os.path.basename(k) for k in f.keyframes[:12]]))
        return f

    def film_during(self, win, secs, label, action, fps=30, rect=None):
        """film (as film) while action() runs: what a person sees during a drag, say. Returns (Film, seconds action took)"""
        import threading
        d = os.path.join(self.dir, 'film-%s' % re.sub(r'[^\w.-]+', '_', label))
        if os.path.isdir(d): shutil.rmtree(d)
        p2, box = Probe(), {}
        th = threading.Thread(target=lambda: box.setdefault('r', p2('film', win.wid if rect is None else ','.join(str(int(v)) for v in rect), secs, fps, d)))
        th.start(); time.sleep(0.2)
        t0 = time.time(); action(); took = time.time() - t0
        th.join()
        try: p2.p.stdin.close(); p2.p.wait(5)
        except Exception: pass
        f = Film(box.get('r', ''), d)
        f.t_action = took
        self.log('%s: %r (action %.2fs)' % (label, f, took))
        self.steps.append(dict(t=time.time() - self.t0, msg='film ' + label, film=os.path.basename(d),
                               frames=[os.path.basename(k) for k in f.keyframes[:12]]))
        return f, took

    def stats(self, win=None, rect=None):
        """picture statistics of a window, or of a screen rectangle (x, y, w, h)"""
        r = self.probe('stats', win.wid) if rect is None else self.probe('statsrect', *[int(v) for v in rect])
        w, h, luma, black, white, colors, hsh = r.split()
        return dict(w=int(w), h=int(h), luma=float(luma), black=float(black), white=float(white), colors=int(colors), hash=hsh)

    def audio(self, app, secs=None):
        """audio rows of the app for the last secs seconds (all when None)"""
        p = os.path.join(self.dir, 'audio-%d.tsv' % app.pid)
        rows = []
        try:
            for l in open(p).readlines()[1:]:
                f = l.rstrip('\n').split('\t')
                rows.append(dict(t=float(f[0]), src=f[1], frames=float(f[2]), rms=float(f[3]), peak=float(f[4]), guest_frames=float(f[5]), guest_rate=float(f[6])))
        except (IOError, OSError): pass
        if secs and rows:
            last = rows[-1]['t']; rows = [r for r in rows if r['t'] > last - secs]
        return Audio(rows)

    def gl_swaps(self, app):
        """OpenGL frames shown so far (whole seconds logged)"""
        p = os.path.join(self.dir, 'gl-%d.tsv' % app.pid)
        try: return sum(int(l.split('\t')[1]) for l in open(p).readlines()[1:])
        except (IOError, OSError, ValueError, IndexError): return 0

    def gl_changed(self, app):
        """OpenGL frames so far that showed something new (read back to a window and differing from the one before)"""
        p = os.path.join(self.dir, 'gl-%d.tsv' % app.pid)
        try: return sum(int(l.split('\t')[2]) for l in open(p).readlines()[1:])
        except (IOError, OSError, ValueError, IndexError): return 0

    def gl_fps(self, app, secs=5):
        p = os.path.join(self.dir, 'gl-%d.tsv' % app.pid)
        try: rows = [l.split('\t') for l in open(p).readlines()[1:]]
        except (IOError, OSError): return None
        rows = rows[-secs:]
        return sum(float(r[1]) for r in rows) / len(rows) if rows else 0.0

    def wait(self, secs): time.sleep(secs)

    def audiomatch(self, ref_wav, cap_wav, start, length):
        """(speed, correlation, reference second) at which the capture plays the reference (audiomatch.c)"""
        src = os.path.join(HERE, 'audiomatch.c')
        if not os.path.exists(AUDIOMATCH) or os.path.getmtime(AUDIOMATCH) < os.path.getmtime(src):
            subprocess.check_call(['clang', '-O2', '-o', AUDIOMATCH, src])
        out = subprocess.run([AUDIOMATCH, ref_wav, cap_wav, '%.1f' % start, '%.1f' % length], capture_output=True, text=True).stdout
        m = re.search(r'speed ([\d.]+) corr ([-\d.]+) at ([\d.]+)', out)
        self.log('audiomatch: %s' % out.strip())
        return (float(m.group(1)), float(m.group(2)), float(m.group(3))) if m else None

    def _nreports(self):
        try: return len(open(REPIDX).readlines())
        except (IOError, OSError): return 0

    def new_reports(self):
        try: return [l.strip() for l in open(REPIDX).readlines()[self.nrep0:]]
        except (IOError, OSError): return []

    def finish(self, error=None):
        for app in self.apps:
            if not app.alive():
                self.check('%s still running at the end' % app.name, False, 'it quit or crashed')
        for r in self.new_reports():
            self.check('no crash or hang report', False, r)
        for app in self.apps:
            try: app.quit()
            except Exception as e: self.log('quit: %s' % e); app.kill()
        try: self.probe('release')
        except Fail: pass
        if error: self.check('scenario ran to the end', False, error)
        try: os.remove(E2E_FLAG)
        except OSError: pass
        json.dump(dict(scenario=self.scenario, results=self.results, steps=self.steps), open(os.path.join(self.dir, 'results.json'), 'w'), indent=1)
        return self.results


# ---------------------------------------------------------------------------------------------- report
def write_report(rundir):
    rows, total = [], {'pass': 0, 'fail': 0, 'warn': 0}
    for rj in sorted(glob.glob(os.path.join(rundir, '*', 'results.json'))):
        d = json.load(open(rj)); sc = d['scenario']
        for r in d['results']:
            total[r['status']] = total.get(r['status'], 0) + 1
        rows.append(d)
    out = ['<!doctype html><meta charset=utf-8><title>Behistun E2E %s</title><style>'
           'body{font:13px -apple-system,sans-serif;margin:24px;color:#222} .pass{color:#1a7f37} .fail{color:#cf222e;font-weight:600}'
           '.warn{color:#9a6700} .n\\/a{color:#888} td{padding:2px 8px;vertical-align:top} img{max-width:360px;border:1px solid #ccc;margin:2px}'
           'details{margin:4px 0}</style>',
           '<h1>Behistun end-to-end run %s</h1><p>%d passed, %d failed, %d warnings</p>' % (
               html.escape(os.path.basename(rundir)), total.get('pass', 0), total.get('fail', 0), total.get('warn', 0))]
    for d in rows:
        sc = d['scenario']; nf = sum(1 for r in d['results'] if r['status'] == 'fail')
        out.append('<h2>%s %s</h2><table>' % (html.escape(sc), '<span class=fail>(%d failed)</span>' % nf if nf else '<span class=pass>(ok)</span>'))
        for r in d['results']:
            out.append('<tr><td class="%s">%s</td><td>%s</td><td>%s</td></tr>' % (r['status'], r['status'].upper(), html.escape(r['name']), html.escape(r['detail'])))
        out.append('</table><details><summary>steps and pictures</summary>')
        for s in d['steps']:
            out.append('<div>%6.1f %s</div>' % (s['t'], html.escape(s['msg'])))
            if s.get('img'): out.append('<img src="%s/%s">' % (html.escape(sc), html.escape(s['img'])))
            for k in s.get('frames', []): out.append('<img src="%s/%s/%s" style="max-width:160px">' % (html.escape(sc), html.escape(s['film']), k))
        out.append('</details>')
    p = os.path.join(rundir, 'report.html')
    open(p, 'w').write('\n'.join(out))
    return p, total


def guest_services_check(t):
    """Before a scenario: the PowerPC side's shared servers answer. A font server (Behistun's fontd agent) left
    wedged by an earlier app - one killed in the middle of a request - hung every app at its first Gestalt call:
    it is reported, then restarted, so that the scenario tests the app and not the leftover."""
    probe = os.path.join(HERE, '..', 'ppc', 'fontinfo')
    if not os.path.exists(probe): return
    try:
        subprocess.run(['/Library/Behistun/ppcx', probe], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=25,
                       env=dict(os.environ, PPCX_ROOT='/Library/Behistun', OAH_GTB='1'))   # (a tool: as difftest runs it)
    except subprocess.TimeoutExpired:
        subprocess.call(['pkill', '-f', 'ppc/fontinfo'])
        t.check('the PowerPC font server answers (before the scenario)', False, 'a font query hung: fontd restarted', severity='warn')
        subprocess.call(['launchctl', 'kickstart', '-k', 'gui/%d/com.behistun.ppc.fontd' % os.getuid()])
        time.sleep(3)


DISCDIR = os.environ.get('E2E_DISCDIR', os.path.expanduser('~/Desktop'))


def disc_attach(t, image):
    """attach a scenario's disc image (its DISC) unless that image is attached already; the mount point to detach
    afterwards, or None"""
    path = image if os.path.isabs(image) else os.path.join(DISCDIR, image)
    try:
        info = subprocess.run(['hdiutil', 'info'], capture_output=True, text=True, timeout=30).stdout
    except Exception:
        info = ''
    if os.path.realpath(path) in info or path in info:
        t.log('disc %s: attached already' % os.path.basename(path)); return None
    if not os.path.exists(path):
        t.log('disc %s: not found (E2E_DISCDIR)' % path); return None
    import plistlib
    r = subprocess.run(['hdiutil', 'attach', '-readonly', '-noverify', '-noautoopen', '-plist', path],
                       capture_output=True, timeout=180)
    if r.returncode:
        t.log('disc %s: hdiutil attach failed: %s' % (os.path.basename(path), r.stderr.decode(errors='replace').strip()))
        return None
    mps = [e['mount-point'] for e in plistlib.loads(r.stdout).get('system-entities', []) if e.get('mount-point')]
    for mp in mps:
        try: os.listdir(mp)                            # (the first look after an attach can get an I/O error)
        except OSError: pass
    time.sleep(3)
    t.log('disc %s attached at %s' % (os.path.basename(path), ', '.join(mps)))
    return mps[0] if mps else None


def disc_detach(t, mp):
    for _ in range(5):
        if subprocess.run(['hdiutil', 'detach', mp], capture_output=True, timeout=60).returncode == 0:
            t.log('disc at %s detached' % mp); return
        time.sleep(5)
    t.log('disc at %s: could not detach' % mp)


def run_scenarios(names, rundir=None):
    import importlib.util
    rundir = rundir or os.path.join(LOGROOT, time.strftime('%Y%m%d-%H%M%S'))
    os.makedirs(rundir, exist_ok=True)
    for name in names:
        path = os.path.join(HERE, 'apps', name + '.py')
        spec = importlib.util.spec_from_file_location('scenario_' + re.sub(r'\W', '_', name), path)
        mod = importlib.util.module_from_spec(spec); spec.loader.exec_module(mod)
        t = Test(name, rundir)
        err = None
        guest_services_check(t)
        disc = getattr(mod, 'DISC', None) and disc_attach(t, mod.DISC)
        try: mod.run(t)
        except Fail as e: err = str(e); t.shot('where it stopped')
        except Exception as e:
            import traceback; err = 'scenario error: %s' % traceback.format_exc(); t.shot('where it stopped')
        t.finish(err)
        t.probe.close()
        if disc:
            time.sleep(5); disc_detach(t, disc)
        time.sleep(3)
    p, total = write_report(rundir)
    print('report: %s  (%s)' % (p, ', '.join('%s %d' % kv for kv in sorted(total.items()))))
    return p


if __name__ == '__main__':
    args = sys.argv[1:]
    if not args or args == ['all']:
        args = sorted(os.path.splitext(os.path.basename(p))[0] for p in glob.glob(os.path.join(HERE, 'apps', '*.py')))
    run_scenarios(args)
