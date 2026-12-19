# Behistun Launcher's Preference Panes window: its buttons stand apart (Other… and Open Pane touched).
import subprocess, time
import e2e


def run(t):
    subprocess.call(['open', '-a', '/Applications/Behistun Launcher.app'])
    pid = 0
    for _ in range(40):
        out = subprocess.run(['pgrep', '-f', 'Behistun Launcher.app/Contents/MacOS'], capture_output=True, text=True).stdout.split()
        if out: pid = int(out[0]); break
        time.sleep(0.5)
    if not pid: raise e2e.Fail('the Launcher did not start')
    app = e2e.App(t, 'Behistun Launcher', '/Applications/Behistun Launcher.app', '/Applications/Behistun Launcher.app', pid)
    time.sleep(3)
    t.menu(app, 'File', 'Preference Panes')
    t.wait(2)
    w = [x for x in app.windows() if x.name == 'Preference Panes']
    if not w: raise e2e.Fail('no Preference Panes window')
    w = w[0]
    t.shot('Preference Panes', w)
    openb = t.find_text('^Open Pane$', win=w, timeout=5)
    other = [x for x in t.ocr(w) if x.text.strip().startswith('Other') and abs(x.center[1] - openb.center[1]) < 8]   # (on the buttons' row)
    if not other: raise e2e.Fail('no Other… button')
    other = other[0]
    # the bezels' gap: between the end of Other…'s button (its text centred in 118 points) and the start of Open Pane's
    t.log('%r %r' % (other, openb))
    gap = (openb.center[0] - 59) - (other.center[0] + 59)
    t.shot('buttons', rect=(other.x - 60, other.y - 12, openb.x + openb.w + 60 - (other.x - 60), 40))
    t.check('Other… and Open Pane stand apart', gap >= 8, 'gap about %d points' % gap)
    subprocess.call(['osascript', '-e', 'tell application id "' + 'io.github.behistun.launcher' + '" to quit'], stderr=subprocess.DEVNULL)
