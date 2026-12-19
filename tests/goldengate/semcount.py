# semcount.py LOG: per semaphore, signals and completed waits from [sem] lines (logged at trap return)
import sys, re, collections
sig = collections.Counter(); wt = collections.Counter(); last = {}
for l in open(sys.argv[1], errors="replace"):
    m = re.match(r"\[sem\] (\d+) trap (-\d+) \((0x[0-9a-f]+|0), (0x[0-9a-f]+|0), (0x[0-9a-f]+|0)\) -> (\S+)", l)
    if not m: continue
    tid, n, a0, a1, a2, r = m.groups(); n = int(n)
    last[tid] = l.strip()
    if n == -33: sig[a0] += 1
    elif n == -36: wt[a0] += 1
    elif n == -37: wt[a0] += 1; sig[a1] += 1
    elif n == -38: wt[a0] += 1
    elif n == -39: wt[a0] += 1; sig[a1] += 1
    elif n == -34: sig[a0] += 1000000   # signal_all
    elif n == -35: sig[a0] += 1         # signal_thread
for s in sorted(set(sig) | set(wt)):
    print("sem %s: signals %d completed waits %d (surplus %d)" % (s, sig[s], wt[s], sig[s] - wt[s]))
for t, l in last.items(): print("last", t, l)
