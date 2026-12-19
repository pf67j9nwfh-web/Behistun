# spinfw.py SPINDUMP PID: print the spindump section of the process with that pid
import sys, re
pid = sys.argv[2]
txt = open(sys.argv[1], errors="replace").read()
parts = re.split(r"\n(?=Process: )", txt)
for p in parts:
    if re.search(r"^Process:\s+\S+ \[%s\]" % pid, p, re.M):
        out = []
        for l in p.splitlines():
            l = re.sub(r"\s+\[0x[0-9a-f]+\]$", "", l)
            out.append(l[:200])
        print("\n".join(out[:400]))
