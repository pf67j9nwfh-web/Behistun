# Mission Control and window tiling with a PowerPC app's window (Word). NOTE: in this VM neither the probe's
# window-list image nor screencapture shows Mission Control's layout (a native TextEdit window stays in place
# too), so this only shows the state; the windows carry only the tag a raw window server window has
# (0x100000000), where an AppKit document window has 0x0300000000482001 more (setting those did not change it).
import time



def run(t):
    app = t.launch('Microsoft Word', timeout=120)
    w = app.main(120, min_w=300, min_h=200)
    t.wait(5)
    t.activate(app)
    t.shot('before', None)
    import subprocess
    subprocess.call(['open', '-a', 'Mission Control'])   # (as its key does; a posted control-up is not taken)
    t.wait(3)
    t.shot('Mission Control', None)
    t.key('esc'); t.wait(2)
