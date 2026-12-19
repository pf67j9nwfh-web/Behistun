# -*- coding: utf-8 -*-
# pyq2.py: code made at run time and called back from C: ctypes callbacks (libffi closures) through qsort and a
# CoreFoundation applier, PyObjC (Foundation classes, a Python subclass of NSObject called from Objective-C,
# selectors with arguments, NSArray sort with a Python comparator), and a C structure round trip. Facts only.
import ctypes, ctypes.util
libc = ctypes.CDLL('/usr/lib/libc.dylib')
CMP = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_int))
calls = [0]
def cmpint(a, b):
    calls[0] += 1
    return a[0] - b[0]
arr = (ctypes.c_int * 8)(5, 3, 9, 1, 7, 2, 8, 4)
libc.qsort(arr, 8, ctypes.sizeof(ctypes.c_int), CMP(cmpint))
print 'qsort', list(arr), calls[0] > 7
class P(ctypes.Structure):
    _fields_ = [('x', ctypes.c_short), ('y', ctypes.c_double), ('z', ctypes.c_char * 4)]
s = P(-3, 2.5, 'abc')
print 'struct', ctypes.sizeof(P), ctypes.string_at(ctypes.addressof(s), ctypes.sizeof(P)).encode('hex')
cf = ctypes.CDLL(ctypes.util.find_library('CoreFoundation'))
cf.CFArrayCreate.restype = ctypes.c_void_p
cf.CFArrayCreate.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p), ctypes.c_long, ctypes.c_void_p]
vals = (ctypes.c_void_p * 3)(10, 20, 30)
a = cf.CFArrayCreate(None, vals, 3, None)
APPLY = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_void_p)
seen = []
class CFRange(ctypes.Structure):
    _fields_ = [('location', ctypes.c_long), ('length', ctypes.c_long)]
cf.CFArrayApplyFunction.argtypes = [ctypes.c_void_p, CFRange, APPLY, ctypes.c_void_p]
cb = APPLY(lambda v, ctx: seen.append(v))
cf.CFArrayApplyFunction(a, CFRange(0, 3), cb, None)
print 'applier', seen
from Foundation import NSObject, NSArray, NSMutableArray, NSString, NSNumber, NSDictionary, NSDate, NSDateFormatter, NSLocale
print 'pyobjc string', repr(NSString.stringWithString_(u'h\xe9llo').uppercaseString()), NSString.stringWithString_('a,b,c').componentsSeparatedByString_(',')
class Acc(NSObject):
    def init(self):
        self = super(Acc, self).init()
        self.total = 0
        return self
    def add_(self, n):
        self.total += n
        return self.total
acc = Acc.alloc().init()
nums = NSMutableArray.arrayWithArray_([NSNumber.numberWithInt_(i) for i in range(1, 11)])
nums.makeObjectsPerformSelector_withObject_('add:', 5) if False else None
for n in nums: acc.performSelector_withObject_('add:', n)
print 'subclass total', acc.total, acc.respondsToSelector_('add:'), Acc.superclass().__name__
srt = NSArray.arrayWithArray_([u'pear', u'Apple', u'fig', u'banana']).sortedArrayUsingFunction_context_(lambda x, y, c: cmp(x.lower(), y.lower()), None)
print 'sorted', list(srt)
d = NSDictionary.dictionaryWithObjectsAndKeys_(u'v1', u'k1', u'v2', u'k2', None)
print 'dict', sorted(d.allKeys()), d[u'k2']
f = NSDateFormatter.alloc().init(); f.setLocale_(NSLocale.alloc().initWithLocaleIdentifier_(u'en_US_POSIX')); f.setDateFormat_(u'yyyy-MM-dd HH:mm')
from Foundation import NSTimeZone
f.setTimeZone_(NSTimeZone.timeZoneForSecondsFromGMT_(0))
print 'date', f.stringFromDate_(NSDate.dateWithTimeIntervalSinceReferenceDate_(3e8))
