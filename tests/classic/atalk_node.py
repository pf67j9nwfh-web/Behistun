# an AppleTalk machine for the Chooser of Mac OS 9 in Classic (CLASSIC_APPLETALK=1), on another computer of the network: python atalk_node.py ITS-IP [seconds]
# It has the address 65290.50 and offers a file server and a LaserWriter of these names, which must show in the Chooser. (Python 2.6 and later)
import socket, struct, sys, time
me = b'B2' + socket.inet_aton(sys.argv[1]); net, node = 65290, 50; end = time.time() + (float(sys.argv[2]) if len(sys.argv) > 2 else 60)
have = [(b'Test Server', b'AFPServer', 200), (b'Test LaserWriter', b'LaserWriter', 201)]
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1); s.bind(('', 6066)); s.settimeout(1)
def b(x): return x if isinstance(x, int) else ord(x)
def log(t): sys.stdout.write(t + '\n'); sys.stdout.flush()
def ps(d, i): n = b(d[i]); return d[i + 1:i + 1 + n], i + 1 + n
def fits(want, name): return want in (b'=', b'') or want.lower() == name.lower()
def frame(dst, snap, d): return dst + me + struct.pack('>H', len(d) + 8) + b'\xaa\xaa\x03' + snap + d
while time.time() < end:
    try: f, a = s.recvfrom(2000)
    except socket.timeout: continue
    src, snap, d = f[6:12], f[17:22], f[22:]
    if src == me: continue
    if snap == b'\0\0\0\x80\xf3':
        op = b(d[7]); who = struct.unpack('>HB', d[25:28]); log('AARP %s from %s: %d.%d' % ({1: 'request', 2: 'response', 3: 'probe'}.get(op, op), a[0], who[0], who[1]))
        if op in (1, 3) and who == (net, node): s.sendto(frame(src, snap, d[:7] + b'\2' + me + b'\0' + struct.pack('>HB', net, node) + src + d[14:18]), (a[0], 6066))
    elif snap == b'\x08\0\x07\x80\x9b':
        n, ck, dn, sn, dd, sd, ds, ss, t = struct.unpack('>HHHHBBBBB', d[:13]); d = d[13:n & 1023]
        if t != 2: log('DDP type %d from %d.%d to %d.%d:%d, %d bytes' % (t, sn, sd, dn, dd, ds, len(d))); continue
        fn, nid = b(d[0]) >> 4, d[1:2]; rn, rd, rs, en = struct.unpack('>HBBB', d[2:7]); o, i = ps(d, 7); ty, i = ps(d, i); z, i = ps(d, i)
        log('NBP %d: %s:%s@%s, answer to %d.%d:%d' % (fn, o.decode('latin1'), ty.decode('latin1'), z.decode('latin1'), rn, rd, rs))
        if fn not in (1, 2): continue
        for name, kind, sock in have:
            if not fits(o, name) or not fits(ty, kind): continue
            r = b'\x31' + nid + struct.pack('>HBBB', net, node, sock, 0) + struct.pack('B', len(name)) + name + struct.pack('B', len(kind)) + kind + b'\1*'
            s.sendto(frame(src, snap, struct.pack('>HHHHBBBBB', len(r) + 13, 0, rn, net, rd, node, rs, 2, 2) + r), (a[0], 6066)); log('  answered: ' + name.decode())
