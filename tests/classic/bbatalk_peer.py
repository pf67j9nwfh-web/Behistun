# the other machine for "bbnet_big peer IP": answers AARP for 255.0.34 and returns DDP frames, as SheepShaver's udptunnel would carry them
import socket, sys
me = b'B2' + socket.inet_aton(sys.argv[1]); s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.bind(('', 6066)); s.settimeout(15)
for i in range(2):
    f, a = s.recvfrom(2000); src = f[6:12]; print(a[0], len(f), f[:14].hex(), src == b'B2' + socket.inet_aton(a[0]))
    if f[17:22] == b'\0\0\0\x80\xf3': f = src + me + f[12:28] + b'\0\2' + me + f[46:50] + f[30:40]; ok = f[40:46] == src
    else: f = src + me + f[12:]
    s.sendto(f, (a[0], 6066))
