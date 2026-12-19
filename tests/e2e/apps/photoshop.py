# Photoshop CS2: its menu bar - open File, move down over the items: File's items stay (the Photoshop
# menu opened instead).
import time

def menu_words(t, x0):
    return ' '.join(tx.text for tx in t.ocr(rect=(max(0, x0 - 40), 24, 520, 600)))

def run(t):
    app = t.launch('Adobe Photoshop CS2', timeout=150, wait_window=False)
    end = time.time() + 150
    while time.time() < end and not t.find_text('^File$', rect=(0, 0, t.screen()[0], 26), timeout=2, quiet=True):
        if not app.alive(): break
    t.wait(60)                                     # (its splash screen, then its palettes)
    t.shot('started', rect=(0, 0) + t.screen())
    f = t.menu(app, 'File')
    t.wait(1)
    words = menu_words(t, f.x)
    t.shot('File menu', rect=(max(0, f.x - 40), 0, 520, 600))
    t.check('File opens the File menu', 'Open' in words and ('New' in words or 'Close' in words), words[:200])
    # the pointer moves down over the items as a person does: down from the title, to the left part of the menu
    # (under the app's name), back to the right
    x0 = f.center[0]
    for i in range(1, 25):
        t.move(x0 - i * 3, 22 + i * 9); time.sleep(0.04)
    for i in range(1, 15):
        t.move(x0 - 72 + i * 8, 238 + i * 4); time.sleep(0.04)
    t.wait(0.5)
    words = menu_words(t, f.x)
    t.shot('File menu after moving down', rect=(0, 0, 900, 600))
    app_menu = any(k in words for k in ('About Photoshop', 'Hide Photoshop', 'Quit Photoshop', 'Services'))
    t.check('File stays open while the pointer moves over its items', 'Open' in words and not app_menu, words[:200])
    t.key('esc'); t.wait(1)
    # the user's recording: File clicked on the left of its title and the pointer left there - the app menu
    # replaced File a moment later (the bold app name's estimated span reached over File's)
    f = t.menu(app, 'File')
    t.move(f.x - 3, 12); t.wait(1.5)
    words = menu_words(t, f.x)
    app_menu = any(k in words for k in ('About Photoshop', 'Hide Photoshop', 'Quit Photoshop', 'Services'))
    t.shot('File menu, pointer on the left of its title', rect=(0, 0, 900, 600))
    t.check('File stays open with the pointer on the left of its title', 'Open' in words and not app_menu, words[:200])
    t.key('esc')
    t.check('responds to the pointer', app.responsive(), app.heartbeat())
