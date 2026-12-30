#!/usr/bin/env python
"""widgethost.py - Shared PowerPC .widgetplugin / NPAPI host for Behistun Panel.

Runs as a single hidden accessory process (PPCX_UI_ELEMENT=1) under
/Library/Behistun/rpython (Snow Leopard 10.6 Python 2.6 + PyObjC + WebKit +
Cocoa; Leopard's Python 2.5 if only that subsystem is installed) so all PowerPC Dashboard widgets share one host with no Dock icon or
menu-bar takeover.

Controlled by Behistun Panel over stdin (one JSON object per line, read
unbuffered via sys.stdin.readline()):
  {"op":"open","id":ID,"path":DIR,"x":X,"y":Y,"w":W,"h":H,"level":LVL}
  {"op":"move","id":ID,"x":X,"y":Y}
  {"op":"level","id":ID,"level":LVL}
  {"op":"show","id":ID}
  {"op":"hide","id":ID}
  {"op":"close","id":ID}
  {"op":"quit"}
"""
from __future__ import with_statement
import sys
import os
import re
import signal
import plistlib
import subprocess
import tempfile
import select
import objc
import json                             # (Python 2.5: Behistun's own, scripts/py25compat)
from Foundation import NSObject, NSBundle, NSURL, NSURLRequest, NSMakeRect, NSMakePoint, NSTimer, NSUserDefaults
from AppKit import (
    NSApplication, NSWindow, NSColor, NSBorderlessWindowMask,
    NSBackingStoreBuffered, NSStatusWindowLevel, NSWorkspace, NSApp, NSScreen
)
import WebKit

PREFS_DIR = os.path.expanduser("~/Library/Application Support/Behistun/WidgetPrefs")
try:
    os.makedirs(PREFS_DIR)
except Exception:
    pass

WIDGET_RESOURCES_SHIM_JS = """
if (typeof window.createGenericButton === "undefined") {
  window.createGenericButton = function(el, text, onclick, width) {
    if (!el) return null;
    var btn = document.createElement("button"); btn.textContent = text || "Done";
    btn.style.cssText = "font:bold 11px Helvetica;padding:2px 10px;border-radius:10px;border:1px solid rgba(255,255,255,0.45);background:rgba(255,255,255,0.2);color:#fff;cursor:pointer;";
    if (onclick) btn.addEventListener("click", onclick, false);
    el.appendChild(btn);
    return { object: btn, setEnabled: function(enabled){ btn.disabled = !enabled; } };
  };
}
if (typeof window.AppleButton === "undefined") {
  window.AppleButton = function(el, text, h, li, lci, lw, mi, mci, ri, rci, rw, onclick) {
    var generic = window.createGenericButton(el, text, onclick, 0);
    this.setEnabled = function(enabled){ if (generic) generic.setEnabled(enabled); };
  };
  window.AppleGlassButton = function(el, text, onclick) {
    return new window.AppleButton(el, text, 20, 0,0,0,0,0,0,0,0, onclick);
  };
}
if (typeof window.AppleInfoButton === "undefined") {
  window.AppleInfoButton = function(el, front, fg, bg, onclick) {
    if (!el) return;
    var btn = document.createElement("div"); btn.textContent = "i";
    btn.style.cssText = "width:14px;height:14px;line-height:14px;text-align:center;font:italic bold 10px Georgia;border-radius:7px;background:rgba(255,255,255,0.25);color:#fff;cursor:pointer;";
    if (onclick) btn.addEventListener("click", onclick, false);
    el.appendChild(btn);
  };
}
if (typeof window.AppleAnimator === "undefined") {
  window.AppleAnimator = function(dur, iv, s, e, cb) {
    this.start = function(){ if (cb) cb(this, e, s, e); };
    this.stop = function(){};
  };
}
"""


LANGUAGE_FOLDERS = {"en": "English", "fr": "French", "de": "German", "ja": "Japanese", "es": "Spanish", "it": "Italian", "nl": "Dutch"}


def load_widget_info(widget_dir):
    info_path = os.path.join(widget_dir, "Info.plist")
    try:
        proc = subprocess.Popen(["/usr/bin/plutil", "-convert", "xml1", "-o", "-", info_path], stdout=subprocess.PIPE)
        xml_data, _ = proc.communicate()
        if xml_data:
            return plistlib.readPlistFromString(xml_data)
    except Exception:
        pass
    try:
        return plistlib.readPlist(info_path)
    except Exception:
        return {}


def localized(wdir, name):
    """a file a page names that is in the widget's language folders only (localizedStrings.js): its path there"""
    if name.startswith("/") or os.path.exists(os.path.join(wdir, name)):
        return name
    langs = [str(l) for l in (NSUserDefaults.standardUserDefaults().stringArrayForKey_("AppleLanguages") or [])]
    for l in [l.split("-")[0] for l in langs] + ["en"]:
        for d in (l, LANGUAGE_FOLDERS.get(l, l)):
            if os.path.exists(os.path.join(wdir, d + ".lproj", name)):
                return d + ".lproj/" + name
    return name


class WidgetWindow(NSWindow):
    """Borderless NSWindow that can become key so Unity/WebKit widgets receive clicks and keys."""
    def canBecomeKeyWindow(self):
        return True

    def canBecomeMainWindow(self):
        return True


class DashboardSystemResult(NSObject):
    """what widget.system() returns: the finished command's output, or with a handler the running command"""
    def initWithOutput_error_status_(self, output_str, error_str, exit_status):
        self = objc.super(DashboardSystemResult, self).init()
        if self is None:
            return None
        self.outputString = output_str
        self.errorString = error_str
        self.status = exit_status
        self._proc = None
        return self

    def start_dir_handler_(self, command, wdir, handler):
        self._files = [tempfile.TemporaryFile(), tempfile.TemporaryFile()]
        self._proc = subprocess.Popen(["/bin/sh", "-c", command], cwd=wdir, close_fds=True, preexec_fn=os.setsid,
                                      stdin=subprocess.PIPE, stdout=self._files[0], stderr=self._files[1])
        self._handler = handler
        NSTimer.scheduledTimerWithTimeInterval_target_selector_userInfo_repeats_(0.05, self, "poll:", None, True)

    def poll_(self, timer):
        if self._handler is not None and self._proc.poll() is None:
            return
        timer.invalidate()
        handler, self._handler = self._handler, None
        if handler is None:                     # (cancelled)
            self._proc.wait()
            return
        for f in self._files:
            f.seek(0)
        self.outputString, self.errorString = [f.read().decode("utf-8", "replace") for f in self._files]
        self.status = self._proc.returncode
        call_handler(handler, self)

    def cancel(self):
        if self._proc is not None and self._handler is not None:
            self._handler = None
            try:
                os.killpg(self._proc.pid, signal.SIGKILL)
            except Exception:
                pass

    def close(self):
        if self._proc is not None:
            self._proc.stdin.close()

    def write_(self, data):
        if self._proc is not None and self._handler is not None:
            try:
                self._proc.stdin.write(unicode(data).encode("utf-8"))
                self._proc.stdin.flush()
            except Exception:
                pass

    def attributeKeys(self):                    # (how WebKit finds the properties of an object that isn't written in Objective-C)
        return ["outputString", "errorString", "status"]

    @classmethod
    def webScriptNameForSelector_(cls, sel):
        return {"cancel": "cancel", "close": "close", "write:": "write"}.get(sel, None)

    @classmethod
    def isSelectorExcludedFromWebScript_(cls, sel):
        return sel not in ("cancel", "close", "write:")

    @classmethod
    def isKeyExcludedFromWebScript_(cls, _key):  # (attributeKeys has only the allowed ones; Leopard's PyObjC garbles the name here)
        return False


def call_handler(handler, res):
    try:
        handler.callWebScriptMethod_withArguments_("call", [None, res])
    except Exception:
        pass


class DashboardWidgetBridge(NSObject):
    def initWithWindow_webview_bundleID_widgetDir_allowSystem_(self, win, wv, bid, wdir, allow_sys):
        self = objc.super(DashboardWidgetBridge, self).init()
        if self is None:
            return None
        self._window = win
        self._web_view = wv
        self._widget_dir = wdir
        self._allow_system = allow_sys
        self.identifier = bid
        self._prefs_path = os.path.join(PREFS_DIR, bid.replace("/", "_") + ".json")
        try:
            with open(self._prefs_path, "r") as h:
                self._prefs = json.load(h)
        except Exception:
            self._prefs = {}
        return self

    def preferenceForKey_(self, key):
        return self._prefs.get(unicode(key), None)

    def setPreference_forKey_(self, value, key):
        k = unicode(key)
        if value is None:
            self._prefs.pop(k, None)
        else:
            self._prefs[k] = unicode(value)
        try:
            with open(self._prefs_path, "w") as h:
                json.dump(self._prefs, h)
        except Exception:
            pass

    def openURL_(self, url_str):
        if url_str:
            NSWorkspace.sharedWorkspace().openURL_(NSURL.URLWithString_(unicode(url_str)))

    def openApplication_(self, bundle_id):
        if bundle_id:
            NSWorkspace.sharedWorkspace().launchAppWithBundleIdentifier_options_additionalEventParamDescriptor_launchIdentifier_(
                unicode(bundle_id), 0, None, None
            )

    def prepareForTransition_(self, _style):
        pass

    def performTransition(self):
        pass

    def setCloseBoxOffset_y_(self, _x, _y):
        pass

    def resizeAndMoveToX_y_w_h_(self, x, y, w, h):      # (y from the top of the screen)
        top = NSScreen.screens()[0].frame().size.height
        self._window.setFrame_display_(NSMakeRect(x, top - y - h, w, h), True)

    def system_endHandler_(self, command, end_handler):
        if not hasattr(end_handler, "callWebScriptMethod_withArguments_"):      # (null, undefined)
            end_handler = None
        res = DashboardSystemResult.alloc().initWithOutput_error_status_("", "", 0)
        try:
            if not self._allow_system:
                res.errorString, res.status = "AllowSystem disabled", 1
            elif end_handler is not None:
                res.start_dir_handler_(unicode(command), self._widget_dir, end_handler)
                return res
            else:
                proc = subprocess.Popen(["/bin/sh", "-c", unicode(command)], cwd=self._widget_dir, stdin=open("/dev/null"),
                                        stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                res.outputString, res.errorString = [o.decode("utf-8", "replace") for o in proc.communicate()]
                res.status = proc.returncode
        except Exception, exc:
            res.errorString, res.status = str(exc), 1
        if end_handler is not None:
            call_handler(end_handler, res)
        return res

    def attributeKeys(self):
        return ["identifier"]

    @classmethod
    def webScriptNameForSelector_(cls, sel):
        return {
            "preferenceForKey:": "preferenceForKey",
            "setPreference:forKey:": "setPreferenceForKey",
            "openURL:": "openURL",
            "openApplication:": "openApplication",
            "prepareForTransition:": "prepareForTransition",
            "performTransition": "performTransition",
            "setCloseBoxOffset:y:": "setCloseBoxOffset",
            "system:endHandler:": "system",
            "resizeAndMoveToX:y:w:h:": "resizeAndMoveTo",
        }.get(sel, None)

    @classmethod
    def isSelectorExcludedFromWebScript_(cls, sel):
        return cls.webScriptNameForSelector_(sel) is None

    @classmethod
    def isKeyExcludedFromWebScript_(cls, _key):
        return False


class WidgetInstance(NSObject):
    def initWithParams_(self, params):
        self = objc.super(WidgetInstance, self).init()
        if self is None:
            return None
        wdir = params["path"]
        x, y = float(params["x"]), float(params["y"])
        w, h = float(params["w"]), float(params["h"])
        lvl = int(params.get("level", NSStatusWindowLevel + 2))
        info = load_widget_info(wdir)
        bid = info.get("CFBundleIdentifier", "widget." + os.path.basename(wdir))
        main_html = info.get("MainHTML", "index.html")
        plugin_name = info.get("Plugin", "")
        allow_sys = bool(info.get("AllowSystem", False))

        self._hidden = False
        self._window = WidgetWindow.alloc().initWithContentRect_styleMask_backing_defer_(
            NSMakeRect(x, y, w, h), NSBorderlessWindowMask, NSBackingStoreBuffered, False
        )
        self._window.setReleasedWhenClosed_(False)     # (Python releases it: closing one crashed)
        self._window.setOpaque_(False)
        self._window.setBackgroundColor_(NSColor.clearColor())
        self._window.setLevel_(lvl)
        self._window.setHasShadow_(True)
        self._window.setMovableByWindowBackground_(False)

        self._web_view = WebKit.WebView.alloc().initWithFrame_frameName_groupName_(
            NSMakeRect(0, 0, w, h), None, None
        )
        self._web_view.setDrawsBackground_(False)
        self._web_view.mainFrame().frameView().setAllowsScrolling_(False)
        self._window.setContentView_(self._web_view)

        self._plugin = self._load_plugin(wdir, plugin_name, self._web_view)
        self._bridge = DashboardWidgetBridge.alloc().initWithWindow_webview_bundleID_widgetDir_allowSystem_(
            self._window, self._web_view, bid, wdir, allow_sys
        )
        self._web_view.setFrameLoadDelegate_(self)
        self._web_view.setUIDelegate_(self)
        self._height = h                    # (the height the Panel knows)
        self._load_html(wdir, main_html)
        self._window.orderFrontRegardless()
        return self

    def _load_plugin(self, wdir, plugin_name, wv):
        if not plugin_name:
            return None
        ppath = os.path.join(wdir, plugin_name)
        if not os.path.isdir(ppath):
            return None
        bnd = NSBundle.bundleWithPath_(ppath)
        if not (bnd and bnd.load()):
            return None
        cls = bnd.principalClass()
        if not cls:
            return None
        if cls.instancesRespondToSelector_("initWithWebView:"):     # (asked of an allocated one, Leopard's PyObjC lost that)
            return cls.alloc().initWithWebView_(wv)
        return cls.alloc().init()

    def _load_html(self, wdir, main_html):
        hpath = os.path.join(wdir, main_html)
        try:
            with open(hpath, "rb") as h:
                raw = h.read()
            try:
                txt = raw.decode("utf-8")
            except Exception:
                txt = raw.decode("latin-1")
            txt = re.compile(r"<script\b([^>]*?)/\s*>", re.IGNORECASE).sub(r"<script\1></script>", txt)
            # Apple's own scripts for widgets (buttons, scroll bars, animations) come with the subsystem; without them, the stand-ins above
            if not os.path.isdir("/System/Library/WidgetResources/AppleClasses"):
                txt = re.compile(r"<script\b[^>]*WidgetResources[^>]*>\s*</script>", re.IGNORECASE).sub("", txt)
            txt = re.compile(r"""(\b(?:src|href)\s*=\s*)(["'])([^"':#?]+)\2""", re.IGNORECASE).sub(lambda m: m.group(1) + m.group(2) + localized(wdir, m.group(3)) + m.group(2), txt)
            base_url = NSURL.fileURLWithPath_(wdir.rstrip("/") + "/")
            self._web_view.mainFrame().loadHTMLString_baseURL_(txt, base_url)
        except Exception:
            self._web_view.mainFrame().loadRequest_(NSURLRequest.requestWithURL_(NSURL.fileURLWithPath_(hpath)))

    def webView_windowScriptObjectAvailable_(self, sender, script_obj):
        script_obj.setValue_forKey_(self._bridge, "widget")
        try:
            script_obj.evaluateWebScript_(WIDGET_RESOURCES_SHIM_JS)
        except Exception:
            pass
        if self._plugin is not None and self._plugin.respondsToSelector_("windowScriptObjectAvailable:"):
            self._plugin.windowScriptObjectAvailable_(script_obj)

    def webView_didFinishLoadForFrame_(self, sender, frame):
        self._web_view.mainFrame().frameView().setAllowsScrolling_(False)
        self._window.display()
        if not self._hidden:
            self._window.orderFrontRegardless()

    def moveTo_(self, pt):
        self._window.setFrameOrigin_(NSMakePoint(pt.x, pt.y + self._height - self._window.frame().size.height))

    # window.resizeTo and moveTo: the Dictionary widget opens to its full height
    def webViewFrame_(self, sender):
        return self._window.frame()

    def webView_setFrame_(self, sender, frame):
        if frame.size.width >= 20 and frame.size.height >= 20:
            self._window.setFrame_display_(frame, True)

    def setLevel_(self, lvl):
        self._window.setLevel_(int(lvl))

    def _evalJS(self, js):
        try:
            so = self._web_view.windowScriptObject()
            if so is not None:
                so.evaluateWebScript_(js)
        except Exception:
            pass

    def showWidget(self):
        self._hidden = False
        self._window.orderFrontRegardless()
        self._evalJS("if(window.widget&&window.widget.onshow)window.widget.onshow();")

    def hideWidget(self):
        self._hidden = True
        self._evalJS("if(window.widget&&window.widget.onhide)window.widget.onhide();")
        self._window.orderOut_(None)

    def closeWidget(self):
        self._hidden = True
        self._evalJS("if(window.widget&&window.widget.onhide)window.widget.onhide();if(window.widget&&window.widget.onremove)window.widget.onremove();")
        try:
            self._web_view.setFrameLoadDelegate_(None)
            self._web_view.setUIDelegate_(None)
            # (out of the window first: Unity's layer was drawn once more after its plug-in had ended, and crashed)
            self._web_view.removeFromSuperview()
            self._web_view.mainFrame().loadHTMLString_baseURL_("", None)
            self._web_view.close()
        except Exception:
            pass
        try:
            self._window.orderOut_(None)
            self._window.close()
        except Exception:
            pass


class HostController(NSObject):
    def init(self):
        self = objc.super(HostController, self).init()
        if self is None:
            return None
        self._widgets = {}
        self._buf = ""
        return self

    def pollStdin_(self, _timer):
        try:
            while True:
                r, _, _ = select.select([0], [], [], 0)
                if not r:
                    break
                chunk = os.read(0, 4096)
                if not chunk:
                    self.handleCommand_("{\"op\":\"quit\"}")
                    return
                self._buf += chunk
                while "\n" in self._buf:
                    line, self._buf = self._buf.split("\n", 1)
                    line = line.strip()
                    if line:
                        self.handleCommand_(line)
        except Exception:
            pass

    def handleCommand_(self, cmd_json):
        try:
            msg = json.loads(unicode(cmd_json))
        except Exception:
            return
        op = msg.get("op")
        wid = msg.get("id", "")
        if op == "open" and wid:
            if wid in self._widgets:
                self._widgets[wid].closeWidget()
            self._widgets[wid] = WidgetInstance.alloc().initWithParams_(msg)
        elif op == "move" and wid in self._widgets:
            self._widgets[wid].moveTo_(NSMakePoint(float(msg["x"]), float(msg["y"])))
        elif op == "level" and wid in self._widgets:
            self._widgets[wid].setLevel_(int(msg["level"]))
        elif op == "show" and wid in self._widgets:
            self._widgets[wid].showWidget()
        elif op == "hide" and wid in self._widgets:
            self._widgets[wid].hideWidget()
        elif op == "close" and wid in self._widgets:
            self._widgets.pop(wid).closeWidget()
            if not self._widgets:
                NSApp.terminate_(None)
        elif op == "quit":
            for w in self._widgets.values():
                w.closeWidget()
            self._widgets.clear()
            NSApp.terminate_(None)


def main():
    app = NSApplication.sharedApplication()
    ctrl = HostController.alloc().init()

    # Legacy single-widget CLI invocation still supported if called standalone
    if len(sys.argv) >= 6:
        init_msg = json.dumps({
            "op": "open", "id": "default", "path": sys.argv[1],
            "x": float(sys.argv[2]), "y": float(sys.argv[3]),
            "w": float(sys.argv[4]), "h": float(sys.argv[5]),
            "level": int(sys.argv[6]) if len(sys.argv) >= 7 else (NSStatusWindowLevel + 2),
        })
        ctrl.performSelectorOnMainThread_withObject_waitUntilDone_("handleCommand:", init_msg, False)

    NSTimer.scheduledTimerWithTimeInterval_target_selector_userInfo_repeats_(0.03, ctrl, "pollStdin:", None, True)
    app.run()


if __name__ == "__main__":
    main()
