# hostq.py: the part of Quartz and AppKit the test tools use, for this Mac rather than the PowerPC side.
# The tests run under rpython (Snow Leopard's PowerPC Python under ppcx); its own Quartz would see
# the PowerPC side's windows. Here every call goes to tools/hostui (native arm64), started once.
#   import hostq as Q
#   from hostq import NSPasteboard, NSStringPboardType, NSRunningApplication
# Python 2.6 compatible.
import os, sys, subprocess, json

_HERE = os.path.dirname(os.path.abspath(__file__))
_SRC = os.path.join(os.path.dirname(_HERE), 'tools', 'hostui.m')
_BIN = os.path.join(os.path.expanduser('~'), 'Library/Caches/Behistun/hostui')

def _build():
    b = os.environ.get('HOSTUI') or _BIN
    if os.environ.get('HOSTUI'): return b
    if os.path.exists(b) and (not os.path.exists(_SRC) or os.path.getmtime(b) >= os.path.getmtime(_SRC)): return b
    if not os.path.isdir(os.path.dirname(b)): os.makedirs(os.path.dirname(b))
    rc = subprocess.call(['/usr/bin/clang', '-arch', 'arm64', '-O2', '-fobjc-arc', '-framework', 'AppKit',
                          '-framework', 'CoreGraphics', '-o', b, _SRC])
    if rc: raise RuntimeError('hostq: could not build %s' % b)
    return b

_P = [None]
def _proc():
    if _P[0] is None or _P[0].poll() is not None:
        _P[0] = subprocess.Popen([_build(), 'serve'], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    return _P[0]

def _cmd(line):
    p = _proc(); p.stdin.write(line + '\n'); p.stdin.flush()
    return p.stdout.readline().rstrip('\n')

# constants (CGWindow.h, CGEventTypes.h)
kCGNullWindowID = 0
kCGWindowListOptionAll = 0
kCGWindowListOptionOnScreenOnly = 1
kCGHIDEventTap = 0
kCGEventSourceStateHIDSystemState = 1
kCGMouseButtonLeft = 0
kCGEventLeftMouseDown, kCGEventLeftMouseUp, kCGEventMouseMoved, kCGEventLeftMouseDragged = 1, 2, 5, 6
kCGEventFlagMaskShift, kCGEventFlagMaskControl = 0x20000, 0x40000
kCGEventFlagMaskAlternate, kCGEventFlagMaskCommand = 0x80000, 0x100000

def CGWindowListCopyWindowInfo(opt, wid=0):
    return json.loads(_cmd('windows ' + ('on' if opt & kCGWindowListOptionOnScreenOnly else 'all')))

def CGEventSourceCreate(state): return None
def CGEventSourceFlagsState(state): return int(_cmd('flags'))

class _Event(object):
    def __init__(self, kind, a, b=0, c=0): self.kind, self.a, self.b, self.c, self.flags = kind, a, b, c, 0

def CGEventCreateMouseEvent(src, t, p, button=0): return _Event('mouse', t, float(p[0]), float(p[1]))
def CGEventCreateKeyboardEvent(src, code, down): return _Event('key', int(code), down and 1 or 0)
def CGEventSetFlags(e, fl): e.flags = int(fl)
def CGEventPost(tap, e):
    if e.kind == 'mouse': _cmd('mouse %d %f %f' % (e.a, e.b, e.c))
    else: _cmd('key %d %d %d' % (e.a, e.b, e.flags))

class _Point(object):
    def __init__(self, x, y): self.x, self.y = x, y
class _Size(object):
    def __init__(self, w, h): self.width, self.height = w, h
class _Rect(object):
    def __init__(self, x, y, w, h): self.origin, self.size = _Point(x, y), _Size(w, h)
def CGRectMake(x, y, w, h): return _Rect(x, y, w, h)
def CGMainDisplayID(): return 0
def CGDisplayBounds(d):
    w, h = [float(v) for v in _cmd('display').split()]
    return _Rect(0, 0, w, h)
def CGEventGetLocation(e=None):
    x, y = [float(v) for v in _cmd('pos').split()]
    return _Point(x, y)

class _Image(object):
    def __init__(self, bpr, w, h, data): self.bpr, self.w, self.h, self.data = bpr, w, h, data
def CGWindowListCreateImage(r, opt=1, wid=0, imgopt=0):
    p = _proc(); p.stdin.write('grab %f %f %f %f\n' % (r.origin.x, r.origin.y, r.size.width, r.size.height)); p.stdin.flush()
    bpr, w, h, n = [int(v) for v in p.stdout.readline().split()]
    data = p.stdout.read(n) if n else ''
    return _Image(bpr, w, h, data) if n else None
def CGImageGetBytesPerRow(img): return img.bpr
def CGImageGetWidth(img): return img.w
def CGImageGetHeight(img): return img.h
def CGImageGetDataProvider(img): return img
def CGDataProviderCopyData(img): return img.data

NSStringPboardType = 'NSStringPboardType'
class _Pasteboard(object):
    def clearContents(self): _cmd('pbclear'); return 0
    def stringForType_(self, t): return json.loads(_cmd('pbget'))[0]
class NSPasteboard(object):
    @staticmethod
    def generalPasteboard(): return _Pasteboard()

class _RunningApp(object):
    def __init__(self, bid): self.bid = bid
    def bundleIdentifier(self): return self.bid or None
class NSRunningApplication(object):
    @staticmethod
    def runningApplicationWithProcessIdentifier_(pid):
        b = _cmd('bundleid %d' % pid)
        return _RunningApp(b) if b else None
