# Pages '09: a 3D chart follows its angle control (the rotation wheel) without lag.
import os, signal, subprocess, time


def run(t):
    app = t.launch('Pages', timeout=180, wait_window=False)
    w = app.main(180, min_w=400, min_h=300)
    t.wait(5)
    t.shot('started', w)
    t.click_text('^Choose$', win=w, timeout=10)
    t.wait(8)
    doc = app.main(30, min_w=400, min_h=300)
    t.log('document %r' % doc)
    t.menu(app, 'Insert', 'Chart')
    t.wait(1)
    t.shot('Insert > Chart', None)
    t.click_text('^3D Bar', timeout=5)
    t.wait(5)
    t.shot('3D chart', doc)
    t.shot('screen with the chart', None)
    wheel = [x for x in app.windows(min_w=60, min_h=60) if not x.name and x.w < 200 and x.h < 200]
    if not wheel: raise Exception('no 3D angle control: %r' % app.windows(min_w=40, min_h=40))
    wh = wheel[0]
    t.shot('angle control', wh)
    cx, cy = wh.x + wh.w // 2, wh.y + wh.h // 2
    def turn():   # a hand dragging the control right and back for about 3 s
        if os.environ.get('E2E_SAMPLE'):   # (the host's view of the rotation: sample, into the test folder)
            subprocess.Popen(['sample', str(app.pid), '6', '-file', os.path.join(t.dir, 'rotate.sample')], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        if os.environ.get('E2E_TOP'):      # (what the Mac's busiest processes are during the rotation)
            subprocess.Popen('top -l 3 -s 2 -o cpu -n 8 -stats pid,command,cpu > "%s"' % os.path.join(t.dir, 'rotate.top'), shell=True)
        if os.environ.get('E2E_PROF'): os.kill(app.pid, signal.SIGUSR1)   # (with E2E_APPENV=PPCX_PROF=1: the guest's profile of it)
        t.move(cx, cy); time.sleep(0.2)
        t.probe('down', cx, cy)
        for i in range(1, 151):
            x = cx + int(40 * __import__('math').sin(i / 150 * 2 * 3.14159))
            t.probe('dragto', x, cy)
            time.sleep(0.02)
        t.probe('up', cx, cy)
        if os.environ.get('E2E_PROF'): os.kill(app.pid, signal.SIGUSR1)
    # the frames the chart showed (ppcx's count of changed frames read back to its window: films of the screen
    # stalled while Pages was this busy)
    c0 = t.gl_changed(app); t0 = time.time()
    turn(); took = time.time() - t0
    t.wait(1.2); c1 = t.gl_changed(app)
    during = (c1 - c0) / took
    lag, last, still = 0.0, c1, 0.0
    while lag < 20:                                 # after the release: how long the chart keeps turning
        t.wait(0.5); lag += 0.5
        c = t.gl_changed(app)
        if c == last: still += 0.5
        else: still, last = 0.0, c
        if still >= 1.5: break
    lag = max(0.0, lag - still)
    t.shot('after rotating', doc)
    t.check('the chart follows the drag', during >= 8, '%.1f new frames a second while dragging for %.1fs' % (during, took))
    t.check('no lag after the drag', lag < 1.0, 'still turning %.1fs after the mouse was released' % lag)
