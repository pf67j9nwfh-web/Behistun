# Build-a-lot 3: its screens and the transitions between them (user report: slow), as frames reaching the screen.
import os

APP = os.path.join(os.environ.get('E2E_PPCAPPS') or os.path.expanduser('~/PPCApps'), 'Build-a-lot 3 v1.1.app')


def gl_rate(t, app, secs):
    """(OpenGL swaps, frames that showed something new) a second over the last secs seconds"""
    p = os.path.join(t.dir, 'gl-%d.tsv' % app.pid)
    try: rows = [l.split('\t') for l in open(p).readlines()[1:]][-int(secs):]
    except (IOError, OSError): return (0, 0)
    if not rows: return (0, 0)
    return (sum(int(r[1]) for r in rows) / float(len(rows)), sum(int(r[2]) for r in rows) / float(len(rows)))


def run(t):
    app = t.launch(APP, timeout=90)
    w = app.main(90)
    f = t.film(w, 30, 'start', fps=20)
    t.log('start: %r; gl %r' % (f, gl_rate(t, app, 30)))
    w = app.main()
    t.shot('after 30 s', w)
    f = t.film(w, 10, 'idle', fps=20)
    t.log('idle: %r; gl %r' % (f, gl_rate(t, app, 10)))
    t.shot('after 40 s', w)
    # the main menu's Options: the dialog's transition in
    t.click(w.x + int(w.w * 0.446), w.y + int(w.h * 0.948))
    f = t.film(w, 3, 'options in', fps=30)
    t.log('options in: %r; runs %s; gl %r' % (f, [(round(a, 2), round(b, 2)) for a, b in f.spans(thresh=0.3, gap=0.2)], gl_rate(t, app, 3)))
    t.shot('options', w)
    t.check('responds to the pointer', app.responsive(), app.heartbeat())
