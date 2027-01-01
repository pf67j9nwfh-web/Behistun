#!/usr/bin/python
# mdsinstall.py - makes the system's list of CSSM's modules, as root, with the Mac OS X subsystem's own Security
# (install.sh runs it: rpython). securityd did this when 10.5 and 10.6 started; without the list no CSSM module
# loads (Office 2008's Setup Assistant stopped at its first page, ExtendScript Toolkit CS4 quit).
# The translator keeps it in the subsystem: ROOT/private/var/db/mds/system (10.5: ROOT/private/var/tmp/mds/system).
import ctypes, sys

libc = ctypes.CDLL("/usr/lib/libSystem.B.dylib")
sec = ctypes.CDLL("/System/Library/Frameworks/Security.framework/Security")


class Mem(ctypes.Structure):  # CSSM_MEMORY_FUNCS: libc's functions ignore the extra last argument
    _fields_ = [(n, ctypes.c_void_p) for n in ("malloc", "free", "realloc", "calloc", "ref")]


mem = Mem(*[ctypes.cast(getattr(libc, n), ctypes.c_void_p).value for n in ("malloc", "free", "realloc", "calloc")])
funcs = (ctypes.c_void_p * 64)()  # MDS_FUNCS
h = ctypes.c_uint32()
r = sec.MDS_Initialize(None, ctypes.byref(mem), funcs, ctypes.byref(h)) or sec.MDS_Install(h)
if r:
    sys.stderr.write("mdsinstall: error %d\n" % r)
sys.exit(r != 0)
