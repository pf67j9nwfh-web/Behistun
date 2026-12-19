# -*- coding: utf-8 -*-
# pyq.py: Snow Leopard's Python 2.6 (PowerPC) through a range of its standard library - numbers, strings and
# unicode, regular expressions, hashlib/zlib/bz2/struct, json, pickle, sqlite3, decimal/fractions, datetime and
# time zones by offset, threading and queue, subprocess, socket loopback, os and tempfile, ctypes into libc,
# xml (ElementTree, minidom), array/collections/itertools, locale-free formatting. Facts only.
import sys, os, re, math, struct, zlib, bz2, hashlib, json, pickle, sqlite3, decimal, fractions, datetime, threading
import Queue, subprocess, socket, tempfile, ctypes, array, collections, itertools, binascii, base64, random, heapq
import xml.etree.ElementTree as ET
from xml.dom import minidom

def p(*a):
    print ' '.join(str(x) for x in a)

p('version', sys.version_info[:3], 'byteorder', sys.byteorder, 'maxint', sys.maxint)
p('float', repr(0.1 + 0.2), math.sqrt(2), math.pi * 1e10, float('1e308') * 10, math.floor(-2.5), round(2.675, 2))
p('int', 2 ** 100, divmod(-7, 3), -7 // 2, 7 % -3, int('ff', 16), hex(2 ** 40))
p('struct', binascii.hexlify(struct.pack('>ihdq', -2, 513, 1.5, 2 ** 40)), struct.unpack('<I', '\x01\x02\x03\x04'))
u = u'h\xe9llo 世界'
p('unicode', len(u), repr(u.encode('utf-8')), repr(u.upper()), u.encode('utf-16-be')[:6].encode('hex'))
p('re', re.findall(r'(\w+)@(\w+)\.com', 'a@b.com, c@d.com'), re.sub(r'(?i)HELLO', 'bye', 'Hello hello'))
data = 'the quick brown fox ' * 200
p('zlib', len(zlib.compress(data)), zlib.crc32(data) & 0xffffffff, zlib.adler32(data) & 0xffffffff)
p('bz2', len(bz2.compress(data)), bz2.decompress(bz2.compress(data)) == data)
p('hash', hashlib.md5(data).hexdigest(), hashlib.sha1(data).hexdigest()[:16], hashlib.sha512(data).hexdigest()[:16])
p('base64', base64.b64encode('\x00\xff\x10behistun'), binascii.crc_hqx('abc', 0))
obj = {'a': [1, 2.5, None, True], 'b': u'\xe9', 'c': {'d': 'e'}}
p('json', json.dumps(obj, sort_keys=True), json.loads('{"x": [1, 2, {"y": null}]}'))
p('pickle', pickle.loads(pickle.dumps(obj, 2)) == obj, len(pickle.dumps(obj, 0)))
db = sqlite3.connect(':memory:')
db.execute('create table t (k integer primary key, v text, f real)')
db.executemany('insert into t (v, f) values (?, ?)', [('x%d' % i, i * 1.5) for i in range(100)])
p('sqlite', sqlite3.sqlite_version, db.execute('select count(*), sum(f), max(v) from t').fetchone(), db.execute("select v from t where k = 42").fetchone())
decimal.getcontext().prec = 30
p('decimal', decimal.Decimal(1) / decimal.Decimal(7), fractions.Fraction(3, 4) + fractions.Fraction(1, 6))
d = datetime.datetime(2009, 3, 8, 1, 30)
p('datetime', d + datetime.timedelta(hours=26), d.isocalendar(), d.strftime('%A %j %U'), datetime.date(2000, 2, 29).toordinal())
results = Queue.Queue(); lock = threading.Lock(); counter = [0]
def work(n):
    for i in xrange(1000):
        lock.acquire(); counter[0] += 1; lock.release()
    results.put(n)
ts = [threading.Thread(target=work, args=(i,)) for i in range(4)]
[t.start() for t in ts]; [t.join() for t in ts]
p('threads', counter[0], sorted(results.get() for _ in range(4)))
out = subprocess.Popen(['/bin/echo', 'from', 'child'], stdout=subprocess.PIPE).communicate()[0]
p('subprocess', repr(out), subprocess.call(['/bin/sh', '-c', 'exit 3']))
srv = socket.socket(); srv.bind(('127.0.0.1', 0)); srv.listen(1)
cl = socket.socket(); cl.connect(srv.getsockname()); conn, addr = srv.accept()
cl.sendall('ping'); got = conn.recv(10); conn.sendall(got.upper()); back = cl.recv(10)
p('socket', got, back, socket.gethostbyname('localhost'), socket.getservbyname('http'))
fd, path = tempfile.mkstemp(); os.write(fd, 'temp data'); os.close(fd)
st = os.stat(path); p('os', st.st_size, oct(st.st_mode & 0777), os.path.basename(path).startswith('tmp')); os.unlink(path)
libc = ctypes.CDLL('/usr/lib/libc.dylib')
p('ctypes', libc.strlen('abcdef'), libc.abs(-5), ctypes.sizeof(ctypes.c_long), ctypes.sizeof(ctypes.c_void_p))
root = ET.fromstring('<r><i n="1">a</i><i n="2">b</i></r>')
p('etree', [e.text for e in root.findall('i')], root.find('i').get('n'), ET.tostring(root)[:20])
p('minidom', minidom.parseString('<a><b>x</b></a>').getElementsByTagName('b')[0].firstChild.data)
a = array.array('i', range(10)); a.byteswap()
p('array', binascii.hexlify(a.tostring()[:8]), collections.deque([1, 2, 3], 2), list(itertools.combinations('abc', 2)))
random.seed(42)
p('random', random.randint(0, 1000), round(random.random(), 6), heapq.nsmallest(3, [5, 1, 9, 3, 7]))
p('format', '%08.3f|%-5s|%x|%e' % (3.14159, 'ab', 255, 12345.678), '{0:>8}|{1:.2%}'.format('r', 0.256))
