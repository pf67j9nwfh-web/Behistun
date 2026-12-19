# Vue 5 Esprit: a scene on a mounted disc image ("Vue 5 Esprit" CD) opens from the Open window.
import os, time

SCENE_DIR = '/Volumes/Vue 5 Esprit/Scenes/Samples 1'
SCENE = '01_Bauhaus'


def dismiss_startup(t, app):
    """the questions Vue asks at launch: compatibility mode after a crash (No: the user's settings stay)"""
    for _ in range(3):
        q = t.find_text('compatibility mode', timeout=25, quiet=True)
        if not q: return
        t.shot('compatibility question', None)
        # (the buttons' small text is not read: No is the last button, at the alert's bottom right)
        al = [x for x in app.windows(min_w=300, min_h=100) if x.x <= q.x <= x.x + x.w and x.y <= q.y <= x.y + x.h]
        if not al: al = [x for x in app.windows(min_w=600, min_h=100) if x.h < 500]
        if not al: t.log('no alert window: %r' % app.windows()); t.wait(2); continue
        a = min(al, key=lambda x: x.w * x.h)
        t.log('alert %r' % a)
        t.click(a.x + a.w - 38, a.y + a.h - 17); t.wait(3)


def run(t):
    if not os.path.isdir(SCENE_DIR):
        t.check('Vue 5 Esprit disc image mounted', None, SCENE_DIR + ' not there'); return
    app = t.launch('Vue5', timeout=180, wait_window=False)
    dismiss_startup(t, app)
    if t.find_text('Welcome', timeout=40, quiet=True):
        t.shot('welcome', None)
        if not t.find_text('^Cl.se$', timeout=6, quiet=True):   # (the button's text is not always read)
            d = t.find_text("show this dialog", timeout=5)   # Close is on its line, at the window's right
            t.click(d.x + 414, d.y + d.h // 2 - 3)
        else: t.click_text('^Cl.se$', timeout=2)
        t.wait(2)
    t.activate(app)
    t.key('o', 'c')
    t.wait(4)
    t.shot('after Cmd-O', None)
    w = app.main(10, min_w=300, min_h=200)
    t.log('main window %r' % w)
    # the scene browser's collection box has buttons below its list: the third opens a scene file from
    # anywhere (the Open window; the first is Choose a Folder, for a new collection)
    t.click(w.x + 156, w.y + 514)
    t.find_text('Enable', timeout=20); t.wait(1)
    dlg = max([x for x in app.windows() if x.name == 'Open'] or app.windows(), key=lambda x: x.w * x.h)
    t.shot('Open window', dlg)
    t.key('g', 'cs')
    t.find_text('the folder', timeout=10); t.wait(0.5)
    t.type(SCENE_DIR); t.wait(0.5); t.key('ret'); t.wait(3)
    t.shot('disc image folder', dlg)
    f = t.find_text('^01.Bauhaus', win=dlg, timeout=10)   # (OCR may read the underscore as a space)
    t.click(*f.center); t.wait(3)
    t.shot('scene selected', dlg)
    t.key('ret'); t.wait(2)
    t.shot('after Open', None)
    ok = False; end = time.time() + 90
    while time.time() < end:
        names = [x.name for x in app.windows()]
        if any('Bauhaus' in n for n in names): ok = True; break
        t.wait(2)
    t.check('the scene on the disc image opens', ok, 'windows: %r' % [x.name for x in app.windows()], img=t.shot('scene opened', None))
