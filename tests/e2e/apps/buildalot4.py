# Build-a-lot 4: the screen transitions. The game draws a transition as a run of frames between two screens
# (menu -> campaign choice -> a level); each must reach the screen, not only the last one.
import os, time
import e2e

APP = os.path.join(os.environ.get('E2E_PPCAPPS') or os.path.expanduser('~/PPCApps'), 'Build-a-lot 4.app')


def at(w, fx, fy):
    return (w.x + int(w.w * fx), w.y + int(w.h * fy))


def run(t):
    app = t.launch(APP, timeout=90)
    w = app.main(90)
    # (the window found first can be the game's loading window, which it orders out when it goes full screen: read
    #  that one and the menu never shows - a stale picture of the loading screen, for 120 s. The main window is
    #  looked for again each time; this failed now and then when the game started quickly, after Build-a-lot 3)
    end = time.time() + 120
    while not t.find_text('OPTIONS', win=w, timeout=3, quiet=True):
        if time.time() > end: raise e2e.Fail('"OPTIONS" not on screen after 120s')
        w2 = app.main(30)
        if w2.wid != w.wid: t.log("the main window is now %r (was %r)" % (w2, w))
        w = w2
    t.wait(4)
    w = app.main()
    t.shot('main menu', w)
    gl0 = t.gl_swaps(app)
    t.click(*at(w, 0.28, 0.958))                      # PLAY CAMPAIGN
    f = t.film(w, 4, 'menu to campaign choice', fps=30)
    sp = f.spans(thresh=0.3, gap=0.2)   # (the film takes a frame every ~40 ms, now and then 120 ms apart)
    t.check('the campaign choice fades in (frames in between, not a cut)', any(b - a >= 0.25 for a, b in sp),
            '%r; runs of change %s; GL frames %s' % (f, [(round(a, 2), round(b, 2)) for a, b in sp], t.gl_swaps(app) - gl0))
    t.shot('campaign choice', w)
    gl0 = t.gl_swaps(app)
    t.click(*at(w, 0.42, 0.593))                      # Main Campaign: PLAY
    f = t.film(w, 8, 'campaign choice to level', fps=30)
    spans = f.spans(thresh=2.0)
    # (Snow Leopard: Build-a-lot 4 cuts into the level after loading, as here; the dialog fades out first)
    t.check('the campaign choice fades out before the level', any(b - a >= 0.2 for a, b in f.spans(thresh=0.3, gap=0.2)),
            '%r; runs of change %s; GL frames %s' % (f, [(round(a, 2), round(b, 2)) for a, b in spans], t.gl_swaps(app) - gl0))
    t.shot('level', app.main())
    t.check('responds to the pointer', app.responsive(), app.heartbeat())
