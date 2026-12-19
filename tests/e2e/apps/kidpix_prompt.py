# Kid Pix Deluxe 4: its YES / NO / CANCEL prompt, ten times in a row - does every NO take? (a NO was lost about one
# time in four in behave's quit and e2e's kidpix). Each round: draw, New, NO; when the picture is not blank after it,
# NO again after a pause, to tell a lost click from a prompt that answered late.
import time, os
from apps.kidpix import start, press


def run(t):
    app = t.launch('Kid Pix Deluxe 4', timeout=120, wait_window=False)
    start(t, app)
    sw, sh = t.screen()
    ox, oy = sw // 2 - 400, sh // 2 - 270
    game = (ox, oy, 800, 580)
    canvas = (ox + 140, oy + 10, 640, 350)
    empty = t.stats(rect=canvas)
    if os.environ.get('KP_BOMB'):   # (KP_BOMB=1: Start Over (the dynamite) first, as e2e kidpix does before its prompt)
        t.drag((ox + 300, oy + 150), (ox + 600, oy + 300), steps=30); t.wait(1)
        press(t, ox + 35, oy + 425); t.wait(2)
        press(t, ox + 464, oy + 240); t.wait(10)
    no_at = None
    took, late, lost = 0, 0, 0
    for r in range(10):
        t.drag((ox + 300, oy + 150 + 10 * r), (ox + 600, oy + 300), steps=30); t.wait(1)
        if os.environ.get('KP_MENU'):   # (KP_MENU=1: the File menu opened and closed first, as e2e kidpix does before its prompt)
            t.menu(app, 'File'); t.wait(1); t.key('esc'); t.wait(1)
        t0 = time.time()
        t.key('n', 'c'); t.wait(4)
        if not no_at:
            no = t.find_text('^NO$', timeout=5, quiet=True)
            no_at = no.center if no else (ox + 399, oy + 330)
            t.log('NO at %r' % (no_at,))
        t.shot('prompt %d' % r, rect=game)
        t.wait(float(os.environ.get('KP_DELAY', '0')))   # (KP_DELAY: seconds more before NO)
        press(t, *no_at, hold=float(os.environ.get('KP_HOLD', '0.15'))); t.wait(3)   # (KP_HOLD: seconds the button is held)
        s = t.stats(rect=canvas)
        if abs(s['white'] - empty['white']) < 0.5:
            took += 1; t.log('round %d: NO took (%.1f s after New)' % (r, time.time() - t0)); continue
        t.shot('not taken %d' % r, rect=game)
        t.log('round %d: NO not taken (white %.1f%%), heartbeat %r' % (r, s['white'], app.heartbeat()))
        t.wait(5); press(t, *no_at); t.wait(3)
        s = t.stats(rect=canvas)
        if abs(s['white'] - empty['white']) < 0.5: late += 1; t.log('round %d: the second NO took' % r)
        else:
            lost += 1; t.log('round %d: the second NO did not take either' % r)
            t.shot('still not %d' % r, rect=game)
            t.key('esc'); t.wait(2)
    t.check('every NO took the first time', took == 10, 'first time %d, second time %d, neither %d' % (took, late, lost))
