# py26compat/sitecustomize.py - what Behistun's tools use from Python 2.7, for Snow Leopard's 2.6
# (rpython puts this folder on PYTHONPATH; Python 2.7 and 3 never load it).
import subprocess
if not hasattr(subprocess, "check_output"):
    def check_output(*popenargs, **kwargs):
        p = subprocess.Popen(stdout=subprocess.PIPE, *popenargs, **kwargs)
        out = p.communicate()[0]
        rc = p.poll()
        if rc:
            e = subprocess.CalledProcessError(rc, kwargs.get("args", popenargs[0] if popenargs else None))
            e.output = out
            raise e
        return out
    subprocess.check_output = check_output
