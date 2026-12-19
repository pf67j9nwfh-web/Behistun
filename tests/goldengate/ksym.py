# ksym.py SLIDE ADDR...: nearest kernel symbols (kernel.release.vmapple) for slid addresses
import subprocess, sys, bisect
k = "/System/Library/Kernels/kernel.release.vmapple"
slide = int(sys.argv[1], 16)
out = subprocess.run(["nm", "-n", k], capture_output=True, text=True).stdout.splitlines()
syms = []
for l in out:
    f = l.split()
    if len(f) >= 3 and f[1] in "tTsS":
        try: syms.append((int(f[0], 16), f[2]))
        except ValueError: pass
addrs = [a for a, _ in syms]
print(len(syms), "symbols")
for a in sys.argv[2:]:
    v = int(a, 16) - slide
    i = bisect.bisect_right(addrs, v) - 1
    print(a, hex(v), syms[i][1] + "+" + hex(v - syms[i][0]) if i >= 0 else "?")
