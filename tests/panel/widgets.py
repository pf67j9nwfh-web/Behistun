"""widgets.py OUTDIR WIDGET.wdgt...: widgets with a PowerPC plug-in in the Panel's host (src/panel/widgethost.py), without the Panel.
ROOT/rpython tests/panel/widgets.py /tmp/w ROOT/Leopard/Library/Widgets/*.wdgt     (BEHISTUN_PY25=1: Leopard's)
Prints for each one its plug-in, script messages and text, front and back (its "showPrefs"), and saves pictures of both.
The windows stay off screen."""
from __future__ import with_statement
import sys, os
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "src", "panel"))
import widgethost as wh
from Foundation import NSObject, NSTimer, NSProcessInfo
from AppKit import NSApplication, NSPNGFileType
OUT, PATHS = sys.argv[1], [p.rstrip("/") for p in sys.argv[2:]]
if not os.path.isdir(OUT): os.makedirs(OUT)

class Probe(wh.WidgetInstance):
    def webView_addMessageToConsole_(self, wv, d):
        print "   js: %s (%s:%s)" % (d.get("message"), os.path.basename(str(d.get("sourceURL"))), d.get("lineNumber"))
    def webView_runJavaScriptAlertPanelWithMessage_initiatedByFrame_(self, wv, m, f):
        print "   alert: %s" % m

class Run(NSObject):
    def next_(self, t):
        self.k = getattr(self, "k", -1) + 1
        if self.k >= len(PATHS): sys.stdout.flush(); os._exit(0)
        self.p = PATHS[self.k]; info = wh.load_widget_info(self.p); self.n = os.path.basename(self.p)[:-5]
        print "%s:" % self.n
        self.w = Probe.alloc().initWithParams_({"path": self.p, "x": -6000, "y": 200, "w": info.get("Width") or 300, "h": info.get("Height") or 300, "level": 0})
        print "   plug-in %s: %s" % (info.get("Plugin"), self.w._plugin and self.w._plugin.className())
        self.later_(("front:", 6))
    def later_(self, a):
        NSTimer.scheduledTimerWithTimeInterval_target_selector_userInfo_repeats_(a[1], self, a[0], None, False)
    def js_(self, s):
        return self.w._web_view.stringByEvaluatingJavaScriptFromString_(s)
    def shot_(self, side):
        v = self.w._web_view; r = v.bounds(); b = v.bitmapImageRepForCachingDisplayInRect_(r); v.cacheDisplayInRect_toBitmapImageRep_(r, b)
        b.representationUsingType_properties_(NSPNGFileType, None).writeToFile_atomically_(os.path.join(OUT, "%s-%s.png" % (self.n, side)), True)
        print "   %s: %s" % (side, " | ".join([x.strip() for x in self.js_("document.body?document.body.innerText:'no body'").split("\n") if x.strip()])[:160].encode("utf-8"))
    def front_(self, t):
        print "   classes: %s" % self.js_("[typeof AppleInfoButton, typeof AppleGlassButton, typeof AppleAnimator, typeof AppleScrollArea, typeof createGenericButton].join(' ')")
        self.shot_("front")
        if os.environ.get("JS"): print "   JS: %s" % self.js_(os.environ["JS"].decode("utf-8")).encode("utf-8"); self.later_(("back:", 5)); return
        self.js_("if(window.onfocus)window.onfocus()")
        r = self.js_("(function(){var f=['showPrefs','showBack','showbackside','showBackside','flipToBack','toggleBack'];for(var i=0;i<f.length;i++)if(typeof window[f[i]]=='function'){try{window[f[i]]({stopPropagation:function(){},preventDefault:function(){}});return f[i]}catch(e){return f[i]+': '+e}}return 'no back'})()")
        print "   back by %s" % r
        self.later_(("back:", 3))
    def back_(self, t):
        self.shot_("back"); print "   title: %s" % self.js_("document.title").encode("utf-8"); print "   window: %d x %d" % tuple(self.w._window.frame().size)
        self.w.closeWidget(); self.w = None; sys.stdout.flush(); self.later_(("next:", 1))

NSApplication.sharedApplication()
r = Run.alloc().init(); r.later_(("next:", 0.1))
NSApplication.sharedApplication().run()
