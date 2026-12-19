# Kid Pix Deluxe 4: the start-over (bomb) animation plays, and the app keeps answering while a prompt is open.
import os, signal


def start(t, app):
    """past the splash and the name screen (GO with the name there), to the drawing screen"""
    app.main(120, min_w=400, min_h=300)
    go = None
    for _ in range(12):
        t.wait(5)
        go = t.find_text('^GO$', timeout=1, quiet=True)
        if go: break
        t.click(t.screen()[0] // 2, t.screen()[1] // 2)   # (a click ends the splash)
    if not go: raise Exception('no name screen')
    t.click(*go.center)
    t.wait(10)


def press(t, x, y, hold=0.15):
    """a click as a hand makes it (Kid Pix reads the button's state: an instant click can go unseen)"""
    t.move(x, y); t.wait(0.1)
    t.probe('down', int(x), int(y)); t.wait(hold); t.probe('up', int(x), int(y)); t.wait(0.3)


def run(t):
    app = t.launch('Kid Pix Deluxe 4', timeout=120, wait_window=False)
    start(t, app)
    sw, sh = t.screen()
    ox, oy = sw // 2 - 400, sh // 2 - 270           # the 800 x 580 game area, centred under the menu bar
    game = (ox, oy, 800, 580)
    t.shot('drawing screen', rect=game)
    canvas = (ox + 140, oy + 10, 640, 350)
    empty = t.stats(rect=canvas)                   # the blank picture, to compare with
    t.drag((ox + 300, oy + 150), (ox + 600, oy + 300), steps=30)
    t.drag((ox + 600, oy + 150), (ox + 300, oy + 300), steps=30)
    t.wait(1)
    before = t.stats(rect=(ox + 110, oy + 10, 680, 350))
    t.shot('drawn', rect=game)
    press(t, ox + 35, oy + 425); t.wait(2)            # the dynamite: Start Over
    t.shot('start over tool', rect=game)
    prof = os.environ.get('KP_PROF')               # (KP_PROF=1 with E2E_APPENV=PPCX_PROF=1: the guest's profile of the effect)
    if prof: os.kill(app.pid, signal.SIGUSR1)
    press(t, ox + 464, oy + 240)                    # on the picture: it blows up
    if os.environ.get('KP_SAMPLE'):                # (KP_SAMPLE=1: the host's view of the effect, by sample)
        __import__('subprocess').Popen(['sample', str(app.pid), '3', '-file', os.path.join(t.dir, 'effect.sample')], stdout=open(os.devnull, 'w'), stderr=open(os.devnull, 'w'))
    f = t.film(None, 8, 'bomb', fps=20, rect=game)   # (the screen: the effect is drawn in a window over the main one)
    if prof: os.kill(app.pid, signal.SIGUSR1)
    t.wait(2)
    after = t.stats(rect=(ox + 110, oy + 10, 680, 350))
    t.shot('after start over', rect=game)
    t.log('picture before %r, after %r' % (before, after))

    # a prompt: a new picture over a drawn one asks whether to save it. Kid Pix froze when one opened.
    t.drag((ox + 300, oy + 150), (ox + 600, oy + 300), steps=30); t.wait(1)
    t.menu(app, 'File'); t.wait(1)
    t.shot('File menu', rect=(0, 0, 600, 500))
    t.key('esc'); t.wait(1)
    t.key('n', 'c'); t.wait(4)
    t.shot('after New', None)
    t.check('answers with the prompt open', app.responsive(5), app.heartbeat())
    t.log('windows %r' % app.windows())
    no = t.find_text('^NO$', timeout=5, quiet=True)
    t.log('NO at %r' % (no,))
    if no: press(t, *no.center)
    else: press(t, ox + 399, oy + 330)              # (NO, where it is)
    t.log('pressed; heartbeat %r' % (app.heartbeat(),))
    t.wait(3)
    blank = t.stats(rect=canvas)
    t.shot('after NO', rect=game)
    t.check('NO: a new, blank picture', abs(blank['white'] - empty['white']) < 0.5 and app.responsive(5), 'white %.1f%% (blank: %.1f%%), %r' % (blank['white'], empty['white'], app.heartbeat()))

    # YES opens a Save window: it answers, and Cancel brings the picture back
    t.drag((ox + 300, oy + 150), (ox + 600, oy + 300), steps=30); t.wait(1)
    t.key('n', 'c'); t.wait(3)
    yes = t.find_text('^YES$', timeout=5, quiet=True)
    if yes: press(t, *yes.center)
    else: press(t, ox + 293, oy + 330)
    t.wait(5)
    tcc = t.find_text('would like to access', timeout=3, quiet=True)
    if tcc:   # macOS asks once whether the app may use the Documents folder (the user allows it: Allow)
        t.shot('macOS asks for the Documents folder', None)
        t.check('no macOS folder-access question over the Save window', False, 'asked: Allow pressed', severity='warn')
        t.click_text('^Allow$', timeout=5); t.wait(3)
    t.shot('Save window', None)
    t.check('the Save window is drawn (its Save As field)', t.find_text('Save As', timeout=10, quiet=True) is not None)
    t.check('answers with the Save window open', app.responsive(5), app.heartbeat())
    t.key('esc'); t.wait(3)
    t.shot('after cancelling Save', None)
    t.check('answers after the Save window', app.responsive(5), app.heartbeat())
