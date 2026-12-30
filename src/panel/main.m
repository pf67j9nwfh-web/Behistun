// Behistun Panel - pseudo macOS Dashboard for PowerPC & Universal .wdgt widgets.
// Supports both Tiger-Snow Leopard fullscreen Overlay mode and Lion-Mojave Windowed/Space mode
// (with native macOS Full Screen support). Pure HTML/JS/CSS widgets run in transparent WKWebViews
// with the Dashboard window.widget bridge; widgets with PowerPC .widgetplugin bundles run under
// Behistun's Snow Leopard WebKit via widgethost.py.

#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>
#import <QuartzCore/QuartzCore.h>
#import <objc/runtime.h>
#import "restorer_bridge.h"

static NSString *const kPrefMode = @"PanelMode";  // @"overlay" (default) or @"windowed"
static NSString *const kPrefOpenWidgets = @"OpenWidgets";  // array of @{ @"path": ..., @"x": ..., @"y": ... }
static const CGFloat kWidgetBarHeight = 148.0;

static NSString *behistunRoot(void) {
    NSFileManager *fm = [NSFileManager defaultManager];
    for (NSString *r in
        @[ @"/Library/Behistun", [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Behistun"] ]) {
        if ([fm isExecutableFileAtPath:[r stringByAppendingPathComponent:@"behistun"]]) return r;
    }
    return @"/Library/Behistun";
}

// the settings for all apps (Behistun Launcher, App Settings), as scripts/behistun reads them
static NSDictionary<NSString *, NSString *> *globalSettings(void) {
    NSMutableDictionary *d = [NSMutableDictionary dictionary];
    NSString *t =
        [NSString stringWithContentsOfFile:[NSHomeDirectory() stringByAppendingPathComponent:
                                                   @"Library/Application Support/Behistun/Settings/global.env"]
                                  encoding:NSUTF8StringEncoding
                                     error:nil];
    for (NSString *l in [t componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet]) {
        NSRange e = [l rangeOfString:@"="];
        if (![l hasPrefix:@"PPCX_"] && ![l hasPrefix:@"OAH_"]) continue;
        if (e.location != NSNotFound && ![[l substringFromIndex:e.location + 1] isEqualToString:@"-"])
            d[[l substringToIndex:e.location]] = [l substringFromIndex:e.location + 1];
    }
    return d;
}

// the subsystem for widgets: Snow Leopard's (32-bit), unless the setting says Leopard's (64-bit) or only that one is
// installed
static BOOL widgetsFromLeopard(void) {
    BOOL (^have)(NSString *) = ^BOOL(NSString *t) {
      return [[NSFileManager defaultManager]
          fileExistsAtPath:[behistunRoot()
                               stringByAppendingFormat:@"/%@System/Library/Frameworks/Carbon.framework", t]];
    };
    return have(@"Leopard/") && (!have(@"") || [globalSettings()[@"OAH_PANEL_LEOPARD"] isEqualToString:@"1"]);
}

static NSString *userWidgetsDir(void) {
    NSString *d = [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Widgets"];
    [[NSFileManager defaultManager] createDirectoryAtPath:d withIntermediateDirectories:YES attributes:nil error:nil];
    return d;
}

static NSDictionary *readWidgetPlist(NSString *wdgtPath) {
    NSString *p = [wdgtPath stringByAppendingPathComponent:@"Info.plist"];
    NSDictionary *d = [NSDictionary dictionaryWithContentsOfFile:p];
    return [d isKindOfClass:[NSDictionary class]] ? d : @{};
}

static NSImage *widgetIcon(NSString *wdgtPath) {
    for (NSString *n in @[ @"Icon.png", @"Default.png", @"icon.png" ]) {
        NSString *p = [wdgtPath stringByAppendingPathComponent:n];
        NSImage *img = [[NSImage alloc] initWithContentsOfFile:p];
        if (img && img.size.width > 0) return img;
    }
    return [NSImage imageWithSystemSymbolName:@"puzzlepiece.extension" accessibilityDescription:@"Widget"];
}

// Custom WKURLSchemeHandler ("bhwdgt://widget/...") that serves widget bundle files directly
// in memory with Tiger-era HTML fixes (<script ... /> -> <script ...></script>), avoiding all
// modern WKWebView file:// sandbox restrictions and never modifying the .wdgt bundle on disk.
static NSString *mimeTypeForPath(NSString *path) {
    NSString *ext = path.pathExtension.lowercaseString;
    if ([ext isEqualToString:@"html"] || [ext isEqualToString:@"htm"]) return @"text/html";
    if ([ext isEqualToString:@"js"]) return @"application/javascript";
    if ([ext isEqualToString:@"css"]) return @"text/css";
    if ([ext isEqualToString:@"png"]) return @"image/png";
    if ([ext isEqualToString:@"jpg"] || [ext isEqualToString:@"jpeg"]) return @"image/jpeg";
    if ([ext isEqualToString:@"gif"]) return @"image/gif";
    if ([ext isEqualToString:@"svg"]) return @"image/svg+xml";
    if ([ext isEqualToString:@"pdf"]) return @"application/pdf";
    if ([ext isEqualToString:@"ttf"]) return @"font/ttf";
    if ([ext isEqualToString:@"otf"]) return @"font/otf";
    if ([ext isEqualToString:@"xml"] || [ext isEqualToString:@"plist"] || [ext isEqualToString:@"xsl"])
        return @"application/xml";
    if ([ext isEqualToString:@"m4v"] || [ext isEqualToString:@"mp4"]) return @"video/mp4";
    return @"application/octet-stream";
}

@interface BHWidgetSchemeHandler : NSObject <WKURLSchemeHandler>
@property(copy) NSString *wdgtPath;
@property(copy) NSString *restorerModule;
@end

@implementation BHWidgetSchemeHandler

- (instancetype)initWithWidgetPath:(NSString *)path bundleID:(NSString *)bid {
    self = [super init];
    if (self) {
        self.wdgtPath = path;
        self.restorerModule = bhRestorerModuleForWidget(bid, path);
    }
    return self;
}

// Hands the web view a file for a bhwdgt: address: from the widget, Apple's WidgetResources, the restorer or its
// cache, never from outside that folder. Scripts and pages are changed on the way where today's web view needs it.
- (void)webView:(WKWebView *)webView startURLSchemeTask:(id<WKURLSchemeTask>)task {
    NSURL *url = task.request.URL;
    NSString *host = url.host.lowercaseString ?: @"widget";
    NSString *rel = url.path ?: @"";
    while ([rel hasPrefix:@"/"]) rel = [rel substringFromIndex:1];
    NSString *baseRoot = nil;
    if ([host isEqualToString:@"wres"])
        baseRoot = bhWidgetResourcesDir();
    else if ([host isEqualToString:@"restorer"])
        baseRoot = bhRestorerDir();
    else if ([host isEqualToString:@"twcache"])
        baseRoot = bhTWCachesDir();
    else
        baseRoot = self.wdgtPath;
    if (!baseRoot.length) {
        [task didFailWithError:[NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorFileDoesNotExist userInfo:nil]];
        return;
    }
    NSString *root = [baseRoot stringByStandardizingPath];
    NSString *full = [[root stringByAppendingPathComponent:rel] stringByStandardizingPath];
    if (![full hasPrefix:root]) {
        [task didFailWithError:[NSError errorWithDomain:NSURLErrorDomain
                                                   code:NSURLErrorNoPermissionsToReadFile
                                               userInfo:nil]];
        return;
    }
    NSData *data = [NSData dataWithContentsOfFile:full];
    if (!data && [host isEqualToString:@"widget"]) {
        // Fallback to English.lproj for localized strings/images if requested at bundle root
        NSString *enFull = [[root stringByAppendingPathComponent:[@"English.lproj" stringByAppendingPathComponent:rel]]
            stringByStandardizingPath];
        if ([enFull hasPrefix:root]) data = [NSData dataWithContentsOfFile:enFull];
    }
    if (!data) {
        [task didFailWithError:[NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorFileDoesNotExist userInfo:nil]];
        return;
    }
    NSString *mime = mimeTypeForPath(full);
    if ([host isEqualToString:@"widget"]) {
        data = bhRestorerTransformData(self.restorerModule, rel, mime, data);
    } else if ([host isEqualToString:@"wres"] &&
               ([mime isEqualToString:@"application/javascript"] || [mime isEqualToString:@"text/css"])) {
        // Rewrite hardcoded file:///System/Library/WidgetResources/ inside AppleClasses (AppleInfoButton,
        // AppleButton, AppleScrollbar, AppleSlider) and decode legacy MacRoman parser JS as UTF-8.
        NSString *txt = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
        if (!txt) txt = [[NSString alloc] initWithData:data encoding:NSMacOSRomanStringEncoding];
        if (txt) {
            NSMutableString *ms = [txt mutableCopy];
            NSRegularExpression *reW =
                [NSRegularExpression regularExpressionWithPattern:@"(?:file://)?/System/Library/WidgetResources/"
                                                          options:NSRegularExpressionCaseInsensitive
                                                            error:nil];
            [reW replaceMatchesInString:ms options:0 range:NSMakeRange(0, ms.length) withTemplate:@"bhwdgt://wres/"];
            data = [ms dataUsingEncoding:NSUTF8StringEncoding];
        }
    }
    NSURLResponse *resp = [[NSURLResponse alloc]
                  initWithURL:url
                     MIMEType:mime
        expectedContentLength:(NSInteger)data.length
             textEncodingName:([mime hasPrefix:@"text/"] || [mime isEqualToString:@"application/javascript"] ||
                                  [mime isEqualToString:@"application/xml"])
                                  ? @"utf-8"
                                  : nil];
    [task didReceiveResponse:resp];
    [task didReceiveData:data];
    [task didFinish];
}

- (void)webView:(WKWebView *)webView stopURLSchemeTask:(id<WKURLSchemeTask>)task {
}

@end

// ---- Dashboard window.widget JavaScript bridge + AppleClasses / genericButton shims ----
static NSString *widgetBridgeJS(NSString *bundleID, NSDictionary *savedPrefs, BOOL allowSystem) {
    NSData *jd = [NSJSONSerialization dataWithJSONObject:savedPrefs ?: @{} options:0 error:nil];
    NSString *jstr = jd ? [[NSString alloc] initWithData:jd encoding:NSUTF8StringEncoding] : @"{}";
    NSString *escID = [[bundleID ?: @"widget" stringByReplacingOccurrencesOfString:@"\\" withString:@"\\\\"]
        stringByReplacingOccurrencesOfString:@"\""
                                  withString:@"\\\""];
    return [NSString stringWithFormat:
            @"(function(){\n"
            @"  var _prefs = %@;\n"
            @"  var _sysCb = {}; var _sysSeq = 1;\n"
            @"  window.__bhSysDone = function(id, out, err, st) {\n"
            @"    var cb = _sysCb[id]; delete _sysCb[id];\n"
            @"    if (cb) try { cb({ outputString: out, errorString: err, status: st }); } catch(e) {}\n"
            @"  };\n"
            @"  window.resizeTo = function(w, h) {\n"
            @"    window.webkit.messageHandlers.bhWidget.postMessage({ op: 'resize', w: Number(w), h: Number(h) });\n"
            @"  };\n"
            @"  window.moveTo = function(x, y) {\n"
            @"    window.webkit.messageHandlers.bhWidget.postMessage({ op: 'move', x: Number(x), y: Number(y) });\n"
            @"  };\n"
            @"  // Guard synchronous XHR to dead 2005 update servers so onload/setup() never freezes or aborts\n"
            @"  (function(){\n"
            @"    var _open = XMLHttpRequest.prototype.open, _send = XMLHttpRequest.prototype.send;\n"
            @"    XMLHttpRequest.prototype.open = function(m, u, async) {\n"
            @"      this.__bhSyncExt = (async === false && /^https?:\\/\\//i.test(String(u || '')));\n"
            @"      return _open.apply(this, arguments);\n"
            @"    };\n"
            @"    XMLHttpRequest.prototype.send = function() {\n"
            @"      if (this.__bhSyncExt) return;\n"
            @"      try { return _send.apply(this, arguments); } catch(e) {}\n"
            @"    };\n"
            @"  })();\n"
            @"  // Cache images drawn via single-Image-src-reuse loops (2005 Tiger WebKit loaded local images sync)\n"
            @"  (function(){\n"
            @"    var _origDraw = CanvasRenderingContext2D.prototype.drawImage;\n"
            @"    var _cache = {};\n"
            @"    CanvasRenderingContext2D.prototype.drawImage = function(img) {\n"
            @"      if (img && img.tagName === 'IMG' && img.src) {\n"
            @"        var key = img.src;\n"
            @"        var c = _cache[key];\n"
            @"        if (!c) { c = new Image(); c.src = key; _cache[key] = c; }\n"
            @"        if (c.complete && c.naturalWidth > 0) {\n"
            @"          var args = Array.prototype.slice.call(arguments);\n"
            @"          args[0] = c;\n"
            @"          return _origDraw.apply(this, args);\n"
            @"        }\n"
            @"        if (!img.complete || img.naturalWidth === 0) return;\n"
            @"      }\n"
            @"      return _origDraw.apply(this, arguments);\n"
            @"    };\n"
            @"  })();\n"
            @"  // 2005 Tiger WebKit synced CSS-sized / percent-sized <canvas> buffer dimensions to layout size;\n"
            @"  // modern HTML5 defaults missing/percent attributes to 300x150 (stretching the drawing).\n"
            @"  (function(){\n"
            @"    function syncCanvas(c) {\n"
            @"      if (c.__bhWAuto === undefined) {\n"
            @"        var wa = c.getAttribute('width') || '', ha = c.getAttribute('height') || '';\n"
            @"        c.__bhWAuto = (!wa || wa.indexOf('%%') !== -1);\n"
            @"        c.__bhHAuto = (!ha || ha.indexOf('%%') !== -1);\n"
            @"        if (wa.indexOf('%%') !== -1) c.style.width = wa;\n"
            @"        if (ha.indexOf('%%') !== -1) c.style.height = ha;\n"
            @"      }\n"
            @"      if (c.__bhWAuto && c.clientWidth > 0 && c.width !== c.clientWidth) c.width = c.clientWidth;\n"
            @"      if (c.__bhHAuto && c.clientHeight > 0 && c.height !== c.clientHeight) c.height = c.clientHeight;\n"
            @"    }\n"
            @"    function syncAll() {\n"
            @"      var cs = document.getElementsByTagName('canvas');\n"
            @"      for (var i = 0; i < cs.length; i++) syncCanvas(cs[i]);\n"
            @"    }\n"
            @"    window.addEventListener('resize', syncAll);\n"
            @"    window.addEventListener('load', syncAll);\n"
            @"    document.addEventListener('DOMContentLoaded', function() {\n"
            @"      syncAll();\n"
            @"      if (typeof ResizeObserver !== 'undefined') {\n"
            @"        var ro = new ResizeObserver(function(entries) {\n"
            @"          for (var i = 0; i < entries.length; i++) syncCanvas(entries[i].target);\n"
            @"        });\n"
            @"        var cs = document.getElementsByTagName('canvas');\n"
            @"        for (var i = 0; i < cs.length; i++) ro.observe(cs[i]);\n"
            @"      }\n"
            @"    });\n"
            @"  })();\n"
            @"  window.widget = {\n"
            @"    identifier: \"%@\",\n"
            @"    onshow: null, onhide: null, onremove: null, ondragstart: null, ondragend: null,\n"
            @"    preferenceForKey: function(k) { return (k in _prefs) ? _prefs[k] : undefined; },\n"
            @"    setPreferenceForKey: function(v, k) {\n"
            @"      if (v === null || v === undefined) delete _prefs[k]; else _prefs[k] = String(v);\n"
            @"      window.webkit.messageHandlers.bhWidget.postMessage({ op: 'setPref', key: String(k), val: (v === null || v === undefined) ? null : String(v) });\n"
            @"    },\n"
            @"    openURL: function(u) { window.webkit.messageHandlers.bhWidget.postMessage({ op: 'openURL', url: String(u) }); },\n"
            @"    openApplication: function(b) { window.webkit.messageHandlers.bhWidget.postMessage({ op: 'openApp', bid: String(b) }); },\n"
            @"    prepareForTransition: function(k) { window.webkit.messageHandlers.bhWidget.postMessage({ op: 'prepTrans', kind: String(k || 'ToBack') }); },\n"
            @"    performTransition: function() { window.webkit.messageHandlers.bhWidget.postMessage({ op: 'perfTrans' }); if (window.widget && typeof window.widget.ontransitioncomplete === 'function') setTimeout(window.widget.ontransitioncomplete, 300); },\n"
            @"    resizeAndMoveTo: function(x, y, w, h) { window.webkit.messageHandlers.bhWidget.postMessage({ op: 'resize', x: x, y: y, w: w, h: h }); },\n"
            @"    closestCity: function() { return 'Cupertino, CA'; },\n"
            @"    usesMetricUnits: function() { return false; },\n"
            @"    setCloseBoxOffset: function(x, y) {},\n"
            @"    setPositionOffset: function(x, y) {},\n"
            @"    ontransitioncomplete: null,\n"
            @"    calculator: {\n"
            @"      evaluateExpression: function(expr, prec) {\n"
            @"        try {\n"
            @"          var c = String(expr || '').replace(/[^0-9.+\\-*\\/()eE\\s]/g, '');\n"
            @"          if (!c.trim()) return '0';\n"
            @"          var v = Function('return (' + c + ')')();\n"
            @"          if (typeof v !== 'number' || !isFinite(v)) return 'Error';\n"
            @"          var p = (prec && prec > 0 && prec <= 16) ? prec : 12;\n"
            @"          var s = Number(v.toPrecision(p)).toString();\n"
            @"          return s;\n"
            @"        } catch(e) { return 'Error'; }\n"
            @"      }\n"
            @"    },\n"
            @"    createMenu: function() {\n"
            @"      var items = [];\n"
            @"      return {\n"
            @"        addMenuItem: function(title) { items.push({ title: String(title || ''), enabled: true, tag: items.length, sep: false }); },\n"
            @"        addSeparatorMenuItem: function() { items.push({ sep: true, tag: -1 }); },\n"
            @"        setMenuItemEnabledAtIndex: function(i, en) { if (items[i]) items[i].enabled = !!en; },\n"
            @"        setMenuItemTagAtIndex: function(i, t) { if (items[i]) items[i].tag = Number(t); },\n"
            @"        getMenuItemTagAtIndex: function(i) { return items[i] ? items[i].tag : -1; },\n"
            @"        popup: function(x, y) {\n"
            @"          var r = prompt('__BHMENU__:' + JSON.stringify({ x: Number(x || 0), y: Number(y || 0), items: items }));\n"
            @"          var n = parseInt(r, 10); return isNaN(n) ? -1 : n;\n"
            @"        }\n"
            @"      };\n"
            @"    },\n"
            @"    system: function(cmd, cb) {\n"
            @"      if (!%@) {\n"
            @"        var r = { outputString: '', errorString: 'AllowSystem disabled', status: 1 };\n"
            @"        if (cb) setTimeout(function(){ cb(r); }, 0); return r;\n"
            @"      }\n"
            @"      if (cb) {\n"
            @"        var id = _sysSeq++; _sysCb[id] = cb;\n"
            @"        window.webkit.messageHandlers.bhWidget.postMessage({ op: 'sysAsync', id: id, cmd: String(cmd) });\n"
            @"        return { cancel: function(){ delete _sysCb[id]; }, close: function(){}, write: function(){} };\n"
            @"      }\n"
            @"      var out = prompt('__BHSYS__:' + String(cmd));\n"
            @"      try { return JSON.parse(out || '{}'); } catch(e) { return { outputString: out || '', errorString: '', status: 0 }; }\n"
            @"    }\n"
            @"  };\n"
            @"  // Tiger/Leopard WidgetResources shims (genericButton.js + AppleClasses)\n"
            @"  if (typeof window.createGenericButton === 'undefined') {\n"
            @"    window.createGenericButton = function(el, text, onclick, width) {\n"
            @"      if (!el) return null;\n"
            @"      var b = document.createElement('button'); b.textContent = text || 'Done';\n"
            @"      b.style.cssText = 'font:bold 11px -apple-system,Helvetica;padding:3px 12px;border-radius:11px;border:1px solid rgba(255,255,255,0.45);background:rgba(255,255,255,0.2);color:#fff;cursor:pointer;' + (width ? ('min-width:' + width + 'px;') : '');\n"
            @"      if (onclick) b.addEventListener('click', onclick);\n"
            @"      el.appendChild(b);\n"
            @"      return { object: b, setEnabled: function(e){ b.disabled = !e; } };\n"
            @"    };\n"
            @"  }\n"
            @"  if (typeof window.AppleButton === 'undefined') {\n"
            @"    window.AppleButton = function(el, text, h, li, lci, lw, mi, mci, ri, rci, rw, onclick) {\n"
            @"      var g = window.createGenericButton(el, text, onclick, 0);\n"
            @"      this.setEnabled = function(e){ if (g) g.setEnabled(e); };\n"
            @"    };\n"
            @"    window.AppleGlassButton = function(el, text, onclick) { return new window.AppleButton(el, text, 20, 0,0,0,0,0,0,0,0, onclick); };\n"
            @"    window.AppleInfoButton = function(el, front, fg, bg, onclick) {\n"
            @"      if (!el) return;\n"
            @"      el.textContent = 'i';\n"
            @"      el.style.cssText += ';width:15px;height:15px;line-height:15px;text-align:center;border-radius:8px;font:italic bold 11px Georgia,serif;color:rgba(255,255,255,0.85);background:rgba(0,0,0,0.35);cursor:pointer;user-select:none;';\n"
            @"      if (onclick) el.addEventListener('click', onclick);\n"
            @"    };\n"
            @"    window.AppleScrollArea = function(el) { this.content = el; this.refresh = function(){}; this.addScrollbar = function(){}; };\n"
            @"    window.AppleVerticalScrollbar = function(el) { this.refresh = function(){}; };\n"
            @"    window.AppleHorizontalScrollbar = function(el) { this.refresh = function(){}; };\n"
            @"  }\n"
            @"  // Keep bottom-anchored absolute children inside collapsible position:relative containers\n"
            @"  // from floating above the container when sibling controls collapse (e.g. Christmas Lights .x).\n"
            @"  (function(){\n"
            @"    function fixBottomFloat() {\n"
            @"      var all = document.getElementsByTagName('*');\n"
            @"      for (var i = 0; i < all.length; i++) {\n"
            @"        var el = all[i];\n"
            @"        if (!el.offsetParent || el.offsetTop >= 0 || el.offsetHeight <= 0) continue;\n"
            @"        var cs = getComputedStyle(el);\n"
            @"        if (cs.position !== 'absolute') continue;\n"
            @"        var b = parseFloat(cs.bottom);\n"
            @"        if (!isFinite(b) || b <= 0) continue;\n"
            @"        var p = el.offsetParent;\n"
            @"        if (getComputedStyle(p).position !== 'relative') continue;\n"
            @"        var need = Math.ceil(b + el.offsetHeight + 4);\n"
            @"        if (p.offsetHeight < need) p.style.minHeight = need + 'px';\n"
            @"      }\n"
            @"    }\n"
            @"    window.addEventListener('load', fixBottomFloat);\n"
            @"    document.addEventListener('DOMContentLoaded', function(){\n"
            @"      fixBottomFloat();\n"
            @"      if (typeof MutationObserver !== 'undefined') {\n"
            @"        new MutationObserver(fixBottomFloat).observe(document.body || document.documentElement, { subtree: true, attributes: true, attributeFilter: ['style', 'class'] });\n"
            @"      }\n"
            @"    });\n"
            @"  })();\n"
            @"  // 2005 Tiger WebKit updated textarea.value when setting textarea.innerText\n"
            @"  (function(){\n"
            @"    var desc = Object.getOwnPropertyDescriptor(HTMLElement.prototype, 'innerText');\n"
            @"    if (desc && desc.set) {\n"
            @"      Object.defineProperty(HTMLTextAreaElement.prototype, 'innerText', {\n"
            @"        get: function() { return this.value; },\n"
            @"        set: function(v) { this.value = (v === null || v === undefined) ? '' : String(v); },\n"
            @"        configurable: true\n"
            @"      });\n"
            @"    }\n"
            @"  })();\n"
            @"  // Dashboard WebView defaults: no outer scrollbars (fixes strict-mode inline <img> overflow on Calculator/Google)\n"
            @"  // and disable HTML5 image dragging so dragging any widget background moves the widget cleanly.\n"
            @"  (function(){\n"
            @"    function addStyle() {\n"
            @"      if (document.getElementById('__bhPanelStyle')) return;\n"
            @"      var root = document.head || document.documentElement;\n"
            @"      if (!root) return;\n"
            @"      var st = document.createElement('style'); st.id = '__bhPanelStyle';\n"
            @"      st.textContent = 'html, body { overflow: hidden !important; } img { -webkit-user-drag: none !important; -webkit-user-select: none; }';\n"
            @"      root.appendChild(st);\n"
            @"    }\n"
            @"    addStyle();\n"
            @"    document.addEventListener('DOMContentLoaded', addStyle);\n"
            @"    window.addEventListener('error', function(e) {\n"
            @"      try { window.webkit.messageHandlers.bhWidget.postMessage({ op: 'jsErr', msg: String(e.message || e) + ' @ ' + String(e.filename || '') + ':' + String(e.lineno || 0) }); } catch(_) {}\n"
            @"    });\n"
            @"  })();\n"
            @"  // Allow dragging widgets from non-interactive areas outside edit mode, and bring clicked widgets to front\n"
            @"  (function(){\n"
            @"    var _dg = null;\n"
            @"    function isInteractive(t) {\n"
            @"      for (var el = t; el && el !== document.body && el !== document.documentElement; el = el.parentElement) {\n"
            @"        if (/^(INPUT|TEXTAREA|SELECT|OPTION|BUTTON|A|AREA)$/.test(el.tagName)) return true;\n"
            @"        if (el.tagName === 'IMG' && el.getAttribute && el.getAttribute('usemap')) return true;\n"
            @"        if (el.onmousedown || el.onmouseup || (el.getAttribute && (el.getAttribute('onmousedown') || el.getAttribute('onmouseup')))) return true;\n"
            @"        if (el.className && /\\b(controls|droptarget|tags)\\b/i.test(String(el.className))) return true;\n"
            @"      }\n"
            @"      return false;\n"
            @"    }\n"
            @"    document.addEventListener('mousedown', function(ev) {\n"
            @"      if (ev.button !== 0) return;\n"
            @"      window.webkit.messageHandlers.bhWidget.postMessage({ op: 'focus' });\n"
            @"      if (!ev.altKey && isInteractive(ev.target)) return;\n"
            @"      ev.preventDefault();\n"
            @"      _dg = { x: ev.screenX, y: ev.screenY, moved: false };\n"
            @"    }, true);\n"
            @"    document.addEventListener('mousemove', function(ev) {\n"
            @"      if (!_dg) return;\n"
            @"      if (!(ev.buttons & 1)) { _dg = null; return; }\n"
            @"      if (Math.hypot(ev.screenX - _dg.x, ev.screenY - _dg.y) >= 4) {\n"
            @"        var sx = _dg.x, sy = _dg.y; _dg.moved = true; _dg = null;\n"
            @"        window.webkit.messageHandlers.bhWidget.postMessage({ op: 'dragStart', sx: sx, sy: sy });\n"
            @"      }\n"
            @"    }, true);\n"
            @"    document.addEventListener('mouseup', function(ev) {\n"
            @"      if (_dg && !_dg.moved && !isInteractive(ev.target)) {\n"
            @"        window.webkit.messageHandlers.bhWidget.postMessage({ op: 'backdropClick' });\n"
            @"      }\n"
            @"      _dg = null;\n"
            @"    }, true);\n"
            @"  })();\n"
            @"%@\n"
            @"})();\n",
        jstr, escID, allowSystem ? @"true" : @"false", bhApplePluginShimsJS()];
}

// ---- Individual Widget Card (hosts either WKWebView or PowerPC widgethost.py) ----
@class BHPanelController;

@interface BHWidgetCard : NSView <WKScriptMessageHandler, WKUIDelegate, WKNavigationDelegate>
@property(weak) BHPanelController *controller;
@property(copy) NSString *wdgtPath;
@property(copy) NSString *bundleID;
@property(copy) NSString *name;
@property(assign) BOOL isPPCPlugin;
@property(assign) BOOL allowSystem;
@property(assign) BOOL fullCanvas;
@property(assign) CGPoint closeInset;
@property(strong) WKWebView *webView;
@property(strong) NSButton *closeBtn;
@property(strong) NSTextField *ppcLabel;
@property(copy) NSString *cardID;
@property(assign) BOOL ppcOpened;
@property(nonatomic, assign) BOOL manageMode;
@end

@protocol BHPanelHostDelegate <NSObject>
- (void)cardDidRequestClose:(BHWidgetCard *)card;
- (void)cardDidMove:(BHWidgetCard *)card;
- (void)cardDidClickBackdrop:(BHWidgetCard *)card;
- (void)cardDidFocus:(BHWidgetCard *)card;
- (NSInteger)preferredPPCWindowLevelForManage:(BOOL)manage;
- (void)ensurePPCHostRunning;
- (void)sendPPCHostJSON:(NSDictionary *)msg;
@end

@interface BHWidgetCard ()
@property(weak) id<BHPanelHostDelegate> hostDelegate;
@end

@implementation BHWidgetCard

// A widget on the panel. One that is only HTML runs in a web view here; one with a PowerPC plug-in runs in the
// PowerPC host, and this view keeps its place.
- (instancetype)initWithWidgetPath:(NSString *)path frame:(NSRect)frame delegate:(id<BHPanelHostDelegate>)del {
    self = [super initWithFrame:frame];
    if (!self) return nil;
    self.cardID = [[NSUUID UUID] UUIDString];
    self.wdgtPath = path;
    self.hostDelegate = del;
    self.wantsLayer = YES;
    self.layer.backgroundColor = [NSColor clearColor].CGColor;

    NSDictionary *info = readWidgetPlist(path);
    self.bundleID = info[@"CFBundleIdentifier"] ?: [@"widget." stringByAppendingString:path.lastPathComponent];
    self.name = info[@"CFBundleDisplayName"] ?: info[@"CFBundleName"] ?: path.lastPathComponent.stringByDeletingPathExtension;
    self.allowSystem = [info[@"AllowSystem"] boolValue] || (bhRestorerModuleForWidget(self.bundleID, path) != nil);
    self.isPPCPlugin = bhWidgetNeedsPPC(path, info);
    CGFloat ix = info[@"CloseBoxInsetX"] ? [info[@"CloseBoxInsetX"] doubleValue] : 4.0;
    CGFloat iy = info[@"CloseBoxInsetY"] ? [info[@"CloseBoxInsetY"] doubleValue] : 4.0;
    self.closeInset = CGPointMake(ix, iy);

    if (self.isPPCPlugin) {
        [self setupPPCPlaceholder];
    } else {
        [self setupWebViewWithInfo:info];
    }

    // Classic circular (x) close badge, shown during Manage mode
    NSButton *cb =
        [[NSButton alloc] initWithFrame:NSMakeRect(MAX(0, ix - 4), frame.size.height - 24 - MAX(0, iy - 4), 24, 24)];
    cb.bordered = NO;
    cb.wantsLayer = YES;
    cb.layer.cornerRadius = 12;
    cb.layer.backgroundColor = [NSColor colorWithWhite:0.1 alpha:0.9].CGColor;
    cb.layer.borderColor = [NSColor whiteColor].CGColor;
    cb.layer.borderWidth = 1.5;
    cb.image = [NSImage imageWithSystemSymbolName:@"xmark" accessibilityDescription:@"Close Widget"];
    cb.contentTintColor = [NSColor whiteColor];
    cb.target = self;
    cb.action = @selector(closeClicked:);
    cb.alphaValue = 0.0;
    cb.hidden = YES;
    cb.autoresizingMask = NSViewMaxXMargin | NSViewMinYMargin;
    [self addSubview:cb];
    self.closeBtn = cb;
    return self;
}

- (NSDictionary *)loadPrefs {
    NSDictionary *all = [[NSUserDefaults standardUserDefaults] dictionaryForKey:@"WidgetPrefs"];
    NSDictionary *mine = [all isKindOfClass:[NSDictionary class]] ? all[self.bundleID] : nil;
    return [mine isKindOfClass:[NSDictionary class]] ? mine : @{};
}

- (void)savePrefKey:(NSString *)key val:(id)val {
    if (!key.length) return;
    NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];
    NSMutableDictionary *all = [[ud dictionaryForKey:@"WidgetPrefs"] mutableCopy] ?: [NSMutableDictionary dictionary];
    NSMutableDictionary *mine = [all[self.bundleID] mutableCopy] ?: [NSMutableDictionary dictionary];
    if (!val || val == [NSNull null])
        [mine removeObjectForKey:key];
    else
        mine[key] = [val description];
    all[self.bundleID] = mine;
    [ud setObject:all forKey:@"WidgetPrefs"];
    [ud synchronize];
}

// Makes the web view with the "widget" object scripts expect, and loads the widget's main page.
- (void)setupWebViewWithInfo:(NSDictionary *)info {
    WKWebViewConfiguration *cfg = [[WKWebViewConfiguration alloc] init];
    WKUserContentController *ucc = [[WKUserContentController alloc] init];
    [ucc addScriptMessageHandler:self name:@"bhWidget"];
    WKUserScript *us =
        [[WKUserScript alloc] initWithSource:widgetBridgeJS(self.bundleID, [self loadPrefs], self.allowSystem)
                               injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                            forMainFrameOnly:NO];
    [ucc addUserScript:us];
    cfg.userContentController = ucc;
    [cfg setURLSchemeHandler:[[BHWidgetSchemeHandler alloc] initWithWidgetPath:self.wdgtPath bundleID:self.bundleID]
                forURLScheme:@"bhwdgt"];

    WKWebView *wv = [[WKWebView alloc] initWithFrame:self.bounds configuration:cfg];
    wv.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [wv setValue:@NO forKey:@"drawsBackground"];
    wv.UIDelegate = self;
    wv.navigationDelegate = self;
    [self addSubview:wv];
    self.webView = wv;

    NSString *mainHTML = info[@"MainHTML"] ?: @"index.html";
    NSString *enc =
        [mainHTML stringByAddingPercentEncodingWithAllowedCharacters:[NSCharacterSet URLPathAllowedCharacterSet]];
    NSURL *wURL = [NSURL URLWithString:[@"bhwdgt://widget/" stringByAppendingString:enc ?: mainHTML]];
    [wv loadRequest:[NSURLRequest requestWithURL:wURL]];
}

- (void)setupPPCPlaceholder {
    self.layer.cornerRadius = 10;
    self.layer.backgroundColor = [NSColor clearColor].CGColor;
    self.layer.borderColor = [NSColor clearColor].CGColor;
    self.layer.borderWidth = 0.0;
    NSTextField *lbl = [NSTextField labelWithString:self.name ?: @"Widget"];
    lbl.textColor = [NSColor colorWithWhite:1.0 alpha:0.8];
    lbl.font = [NSFont systemFontOfSize:11 weight:NSFontWeightMedium];
    lbl.alignment = NSTextAlignmentCenter;
    lbl.frame = NSMakeRect(6, 4, self.bounds.size.width - 12, 16);
    lbl.autoresizingMask = NSViewWidthSizable | NSViewMaxYMargin;
    lbl.hidden = YES;
    [self addSubview:lbl];
    self.ppcLabel = lbl;
}

- (void)startPPCHostIfNeeded {
    if (!self.isPPCPlugin || !self.window) return;
    // (a new host knows none of the widgets: it clears every card's ppcOpened)
    [self.hostDelegate ensurePPCHostRunning];
    if (self.ppcOpened) return;
    NSRect sr = [self.window convertRectToScreen:[self convertRect:self.bounds toView:nil]];
    NSInteger lvl = [self.hostDelegate preferredPPCWindowLevelForManage:self.manageMode];
    [self.hostDelegate sendPPCHostJSON:@{
        @"op" : @"open",
        @"id" : self.cardID,
        @"path" : self.wdgtPath,
        @"x" : @(round(sr.origin.x)),
        @"y" : @(round(sr.origin.y)),
        @"w" : @(round(sr.size.width)),
        @"h" : @(round(sr.size.height)),
        @"level" : @(lvl)
    }];
    self.ppcOpened = YES;
}

- (void)syncPPCPosition {
    if (!self.isPPCPlugin || !self.ppcOpened || !self.window) return;
    NSRect sr = [self.window convertRectToScreen:[self convertRect:self.bounds toView:nil]];
    [self.hostDelegate sendPPCHostJSON:@{
        @"op" : @"move",
        @"id" : self.cardID,
        @"x" : @(round(sr.origin.x)),
        @"y" : @(round(sr.origin.y))
    }];
}

- (void)syncPPCLevel {
    if (!self.isPPCPlugin || !self.ppcOpened) return;
    NSInteger lvl = [self.hostDelegate preferredPPCWindowLevelForManage:self.manageMode];
    [self.hostDelegate sendPPCHostJSON:@{@"op" : @"level", @"id" : self.cardID, @"level" : @(lvl)}];
}

// Shows or hides the close button and, for a PowerPC widget, the card behind which it goes meanwhile.
- (void)setManageMode:(BOOL)manage {
    _manageMode = manage;
    if (manage) {
        self.closeBtn.hidden = NO;
        [self addSubview:self.closeBtn positioned:NSWindowAbove relativeTo:nil];
        [NSAnimationContext runAnimationGroup:^(NSAnimationContext *ctx) {
          ctx.duration = 0.20;
          self.closeBtn.animator.alphaValue = 1.0;
        }];
    } else {
        [NSAnimationContext
            runAnimationGroup:^(NSAnimationContext *ctx) {
              ctx.duration = 0.18;
              self.closeBtn.animator.alphaValue = 0.0;
            }
            completionHandler:^{
              if (self.closeBtn.alphaValue < 0.05) self.closeBtn.hidden = YES;
            }];
    }
    if (self.isPPCPlugin) {
        self.layer.backgroundColor =
            manage ? [NSColor colorWithWhite:0.15 alpha:0.22].CGColor : [NSColor clearColor].CGColor;
        self.layer.borderColor =
            manage ? [NSColor colorWithWhite:1.0 alpha:0.35].CGColor : [NSColor clearColor].CGColor;
        self.layer.borderWidth = manage ? 1.0 : 0.0;
        self.ppcLabel.hidden = !manage;
        /* In manage/edit mode, drop PPC widget behind the translucent edit card so drags and (x) clicks hit the card.
         */
        [self syncPPCLevel];
    }
}

- (void)notifyShow:(BOOL)shown {
    if (self.webView) {
        NSString *fn = shown ? @"if(window.widget&&window.widget.onshow)window.widget.onshow();"
                             : @"if(window.widget&&window.widget.onhide)window.widget.onhide();";
        [self.webView evaluateJavaScript:fn completionHandler:nil];
    }
    if (self.isPPCPlugin) {
        if (shown) {
            [self startPPCHostIfNeeded];
            [self syncPPCLevel];
            [self syncPPCPosition];
            [self.hostDelegate sendPPCHostJSON:@{@"op" : @"show", @"id" : self.cardID}];
        } else if (self.ppcOpened) {
            [self.hostDelegate sendPPCHostJSON:@{@"op" : @"hide", @"id" : self.cardID}];
        }
    }
}

- (void)teardown {
    if (self.webView) {
        [self.webView evaluateJavaScript:@"if(window.widget&&window.widget.onremove)window.widget.onremove();"
                       completionHandler:nil];
        [self.webView.configuration.userContentController removeScriptMessageHandlerForName:@"bhWidget"];
    }
    if (self.isPPCPlugin && self.ppcOpened) {
        [self.hostDelegate sendPPCHostJSON:@{@"op" : @"close", @"id" : self.cardID}];
        self.ppcOpened = NO;
    }
}

- (void)closeClicked:(id)sender {
    [self.hostDelegate cardDidRequestClose:self];
}

// widget.system(): runs a shell command and returns its output, errors and exit status. Waits until it has ended.
- (NSDictionary *)runShellCommand:(NSString *)cmd {
    NSDictionary *fk = bhHandleFlightKeyCommand(cmd ?: @"");
    if (fk) return fk;
    NSTask *t = [[NSTask alloc] init];
    t.launchPath = @"/bin/sh";
    t.arguments = @[ @"-c", cmd ?: @"" ];
    if (self.wdgtPath.length) t.currentDirectoryPath = self.wdgtPath;
    NSPipe *op = [NSPipe pipe], *ep = [NSPipe pipe];
    t.standardOutput = op;
    t.standardError = ep;
    @try {
        [t launch];
        // both at once: a command that fills the error pipe (64 KB) waits until it is read, and never ends its output
        __block NSData *ed = nil;
        dispatch_group_t errors = dispatch_group_create();
        dispatch_group_async(errors, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0),
            ^{ ed = [ep.fileHandleForReading readDataToEndOfFile]; });
        NSData *od = [op.fileHandleForReading readDataToEndOfFile];
        dispatch_group_wait(errors, DISPATCH_TIME_FOREVER);
        [t waitUntilExit];
        return @{
            @"outputString" : [[NSString alloc] initWithData:od encoding:NSUTF8StringEncoding] ?: @"",
            @"errorString" : [[NSString alloc] initWithData:ed encoding:NSUTF8StringEncoding] ?: @"",
            @"status" : @(t.terminationStatus),
        };
    } @catch (NSException *e) {
        return @{@"outputString" : @"", @"errorString" : e.reason ?: @"failed", @"status" : @1};
    }
}

// Carries out what the widget's script asks for: settings, opening pages and applications, resizing, moving,
// dragging.
- (void)userContentController:(WKUserContentController *)ucc didReceiveScriptMessage:(WKScriptMessage *)msg {
    NSDictionary *d = [msg.body isKindOfClass:[NSDictionary class]] ? msg.body : nil;
    if (!d) return;
    NSString *op = d[@"op"];
    if ([op isEqualToString:@"setPref"]) {
        [self savePrefKey:d[@"key"] val:d[@"val"]];
    } else if ([op isEqualToString:@"openURL"]) {
        NSURL *u = [NSURL URLWithString:d[@"url"] ?: @""];
        if (u) [[NSWorkspace sharedWorkspace] openURL:u];
    } else if ([op isEqualToString:@"openApp"]) {
        NSString *bid = d[@"bid"];
        NSURL *u = bid ? [[NSWorkspace sharedWorkspace] URLForApplicationWithBundleIdentifier:bid] : nil;
        if (u)
            [[NSWorkspace sharedWorkspace] openApplicationAtURL:u
                                                  configuration:[NSWorkspaceOpenConfiguration configuration]
                                              completionHandler:nil];
    } else if ([op isEqualToString:@"perfTrans"]) {
        CATransition *tr = [CATransition animation];
        tr.type = kCATransitionFade;
        tr.duration = 0.28;
        [self.layer addAnimation:tr forKey:@"flip"];
    } else if ([op isEqualToString:@"resize"]) {
        CGFloat nw = [d[@"w"] doubleValue], nh = [d[@"h"] doubleValue];
        NSRect sb = self.superview ? self.superview.bounds : NSMakeRect(0, 0, 1440, 900);
        if (nw >= 40 && nh >= 40) {
            if (nw >= sb.size.width * 0.9 && nh >= sb.size.height * 0.9) {
                // Full-screen edge widget (e.g. Christmas Lights 2)
                self.fullCanvas = YES;
                self.frame = sb;
                self.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
                self.closeBtn.frame = NSMakeRect(16, sb.size.height - 40, 24, 24);
                // Place behind other widgets so it frames the screen without blocking them
                if (self.superview) {
                    NSView *first = self.superview.subviews.firstObject;
                    if (first && first != self)
                        [self.superview addSubview:self positioned:NSWindowBelow relativeTo:first];
                }
            } else {
                nw = MIN(nw, sb.size.width);
                nh = MIN(nh, sb.size.height);
                NSRect f = self.frame;
                f.origin.y += (f.size.height - nh);
                f.size.width = nw;
                f.size.height = nh;
                self.frame = f;
                self.closeBtn.frame =
                    NSMakeRect(MAX(0, self.closeInset.x - 4), nh - 24 - MAX(0, self.closeInset.y - 4), 24, 24);
            }
        }
    } else if ([op isEqualToString:@"move"]) {
        if (!self.fullCanvas) {
            // Dashboard counts y from the top of the screen
            CGFloat nx = [d[@"x"] doubleValue], ny = [d[@"y"] doubleValue];
            [self setFrameOrigin:NSMakePoint(nx, self.superview.bounds.size.height - ny - self.frame.size.height)];
        }
    } else if ([op isEqualToString:@"twFetch"]) {
        NSNumber *tid = d[@"id"];
        NSArray *targs = [d[@"args"] isKindOfClass:[NSArray class]] ? d[@"args"] : @[];
        __weak typeof(self) wself = self;
        bhTwFetch(targs, ^(BOOL ok, NSString *payload) {
          __strong typeof(self) sself = wself;
          if (!sself || !sself.webView) return;
          NSData *jd = [NSJSONSerialization dataWithJSONObject:@[ tid ?: @0, @(ok), payload ?: @"" ]
                                                       options:0
                                                         error:nil];
          NSString *jargs = jd ? [[NSString alloc] initWithData:jd encoding:NSUTF8StringEncoding]
                               : @"[0,false,"
                                  "]";
          [sself.webView
              evaluateJavaScript:[NSString
                                     stringWithFormat:@"window.__bhTwDone && window.__bhTwDone.apply(null, %@);", jargs]
               completionHandler:nil];
        });
    } else if ([op isEqualToString:@"sysAsync"] && self.allowSystem) {
        NSNumber *sid = d[@"id"];
        NSString *cmd = d[@"cmd"];
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
          NSDictionary *res = [self runShellCommand:cmd];
          NSData *jd = [NSJSONSerialization
              dataWithJSONObject:@[ sid ?: @0, res[@"outputString"], res[@"errorString"], res[@"status"] ]
                         options:0
                           error:nil];
          NSString *args = jd ? [[NSString alloc] initWithData:jd encoding:NSUTF8StringEncoding] : @"[0,'','',1]";
          dispatch_async(dispatch_get_main_queue(), ^{
            [self.webView evaluateJavaScript:[NSString stringWithFormat:@"window.__bhSysDone.apply(null, %@);", args]
                           completionHandler:nil];
          });
        });
    } else if ([op isEqualToString:@"focus"]) {
        if (!self.fullCanvas) [self.hostDelegate cardDidFocus:self];
    } else if ([op isEqualToString:@"jsErr"]) {
        if (getenv("BH_PANEL_DEBUG"))
            fprintf(
                stderr, "[panel-js] %s: %s\n", self.name.UTF8String ?: "?", [d[@"msg"] description].UTF8String ?: "");
    } else if ([op isEqualToString:@"dragStart"]) {
        if (!self.fullCanvas) {
            [self.hostDelegate cardDidFocus:self];
            [self beginTrackingDrag];
        }
    } else if ([op isEqualToString:@"backdropClick"]) {
        if (self.fullCanvas) [self.hostDelegate cardDidClickBackdrop:self];
    }
}

// The script waits for an answer with prompt(): used for pop-up menus ("__BHMENU__:") and widget.system()
// ("__BHSYS__:"), which need one at once.
- (void)webView:(WKWebView *)wv
    runJavaScriptTextInputPanelWithPrompt:(NSString *)prompt
                              defaultText:(NSString *)def
                         initiatedByFrame:(WKFrameInfo *)frame
                        completionHandler:(void (^)(NSString *))completionHandler {
    if ([prompt hasPrefix:@"__BHMENU__:"]) {
        NSData *jd = [[prompt substringFromIndex:11] dataUsingEncoding:NSUTF8StringEncoding];
        NSDictionary *md = jd ? [NSJSONSerialization JSONObjectWithData:jd options:0 error:nil] : nil;
        NSArray *items = [md[@"items"] isKindOfClass:[NSArray class]] ? md[@"items"] : @[];
        NSMenu *menu = [[NSMenu alloc] initWithTitle:@""];
        menu.autoenablesItems = NO;
        __block NSInteger picked = -1;
        for (NSDictionary *it in items) {
            if ([it[@"sep"] boolValue]) {
                [menu addItem:[NSMenuItem separatorItem]];
                continue;
            }
            NSMenuItem *mi = [[NSMenuItem alloc] initWithTitle:it[@"title"] ?: @""
                                                        action:@selector(menuItemPicked:)
                                                 keyEquivalent:@""];
            mi.target = self;
            mi.enabled = [it[@"enabled"] boolValue];
            mi.tag = [it[@"tag"] integerValue];
            objc_setAssociatedObject(mi, "pickBlock", ^(NSInteger t) { picked = t; }, OBJC_ASSOCIATION_COPY_NONATOMIC);
            [menu addItem:mi];
        }
        CGFloat mx = [md[@"x"] doubleValue], my = [md[@"y"] doubleValue];
        NSPoint loc = NSMakePoint(mx, MAX(0, self.bounds.size.height - my));
        [menu popUpMenuPositioningItem:nil atLocation:loc inView:self];
        completionHandler([NSString stringWithFormat:@"%ld", (long)picked]);
        return;
    }
    if ([prompt hasPrefix:@"__BHSYS__:"] && self.allowSystem) {
        NSString *cmd = [prompt substringFromIndex:10];
        NSDictionary *res = [self runShellCommand:cmd];
        NSData *jd = [NSJSONSerialization dataWithJSONObject:res options:0 error:nil];
        completionHandler(jd ? [[NSString alloc] initWithData:jd encoding:NSUTF8StringEncoding] : @"{}");
        return;
    }
    completionHandler(def);
}

// Moves the widget with the mouse until the button is released.
- (void)beginTrackingDrag {
    if (([NSEvent pressedMouseButtons] & 1) == 0) return;
    NSPoint startMouse = [NSEvent mouseLocation];
    NSPoint startOrig = self.frame.origin;
    NSEventMask mask = NSEventMaskLeftMouseDragged | NSEventMaskLeftMouseUp;
    while (YES) {
        NSEvent *ev = [self.window nextEventMatchingMask:mask
                                               untilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]
                                                  inMode:NSEventTrackingRunLoopMode
                                                 dequeue:YES];
        if (!ev) {
            if (([NSEvent pressedMouseButtons] & 1) == 0) {
                [self.hostDelegate cardDidMove:self];
                break;
            }
            continue;
        }
        if (ev.type == NSEventTypeLeftMouseDragged) {
            NSPoint cur = [NSEvent mouseLocation];
            NSPoint np =
                NSMakePoint(round(startOrig.x + (cur.x - startMouse.x)), round(startOrig.y + (cur.y - startMouse.y)));
            [self setFrameOrigin:np];
            [self syncPPCPosition];
        } else if (ev.type == NSEventTypeLeftMouseUp) {
            [self.hostDelegate cardDidMove:self];
            break;
        }
    }
}

- (void)menuItemPicked:(NSMenuItem *)mi {
    void (^blk)(NSInteger) = objc_getAssociatedObject(mi, "pickBlock");
    if (blk) blk(mi.tag);
}

- (void)mouseDown:(NSEvent *)ev {
    if (!self.fullCanvas) {
        [self.hostDelegate cardDidFocus:self];
        [self beginTrackingDrag];
    }
}

@end

// ---- Canvas View (draws Overlay scrim OR Lion-Mojave subtle grid + water ripple + .wdgt drop) ----
@interface BHCanvasView : NSView
@property(assign) BOOL overlayMode;
@property(copy) void (^onBackdropClick)(void);
@property(copy) void (^onDropWidgets)(NSArray<NSString *> *paths);
- (void)playWaterRippleAtPoint:(NSPoint)center baseRadius:(CGFloat)baseR;
@end

@implementation BHCanvasView

- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (!self) return nil;
    [self registerForDraggedTypes:@[ NSPasteboardTypeFileURL ]];
    return self;
}

- (void)drawRect:(NSRect)dirtyRect {
    if (self.overlayMode) {
        [[NSColor colorWithWhite:0.0 alpha:0.52] setFill];
        NSRectFill(dirtyRect);
    } else {
        // Classic Lion-Mojave Dashboard dark-grid space backdrop
        [[NSColor colorWithCalibratedWhite:0.15 alpha:1.0] setFill];
        NSRectFill(dirtyRect);
        [[NSColor colorWithCalibratedWhite:0.20 alpha:0.6] setStroke];
        NSBezierPath *grid = [NSBezierPath bezierPath];
        grid.lineWidth = 1.0;
        CGFloat step = 28.0;
        for (CGFloat x = 0; x < self.bounds.size.width; x += step) {
            [grid moveToPoint:NSMakePoint(x + 0.5, 0)];
            [grid lineToPoint:NSMakePoint(x + 0.5, self.bounds.size.height)];
        }
        for (CGFloat y = 0; y < self.bounds.size.height; y += step) {
            [grid moveToPoint:NSMakePoint(0, y + 0.5)];
            [grid lineToPoint:NSMakePoint(self.bounds.size.width, y + 0.5)];
        }
        [grid stroke];
    }
}

// Classic Mac OS X Tiger Dashboard concentric water-ripple splash animation
- (void)playWaterRippleAtPoint:(NSPoint)center baseRadius:(CGFloat)baseR {
    NSView *host = [[NSView alloc] initWithFrame:self.bounds];
    host.wantsLayer = YES;
    host.layer.backgroundColor = [NSColor clearColor].CGColor;
    [self addSubview:host];
    if (!host.layer) {
        [host removeFromSuperview];
        return;
    }
    CGFloat maxR = MAX(baseR + 150.0, 210.0);
    CFTimeInterval now = CACurrentMediaTime();
    CAMediaTimingFunction *easeOut = [CAMediaTimingFunction functionWithControlPoints:0.15:0.75:0.35:1.0];

    for (int i = 0; i < 3; i++) {
        CAShapeLayer *ring = [CAShapeLayer layer];
        CGFloat startR = MAX(18.0, baseR * 0.28) + i * 10.0;
        CGFloat endR = maxR + i * 32.0;
        ring.frame = self.bounds;
        ring.fillColor = [NSColor clearColor].CGColor;
        ring.strokeColor = [NSColor colorWithWhite:1.0 alpha:(0.58 - i * 0.14)].CGColor;
        ring.lineWidth = (i == 0) ? 7.0 : ((i == 1) ? 4.5 : 2.5);
        ring.shadowColor = [NSColor colorWithWhite:0.0 alpha:0.55].CGColor;
        ring.shadowRadius = 4.0;
        ring.shadowOpacity = 0.7;
        ring.shadowOffset = CGSizeMake(0, -1.5);
        ring.opacity = 0.0;

        CGMutablePathRef p0 = CGPathCreateMutable();
        CGPathAddEllipseInRect(p0, NULL, CGRectMake(center.x - startR, center.y - startR, startR * 2, startR * 2));
        CGMutablePathRef p1 = CGPathCreateMutable();
        CGPathAddEllipseInRect(p1, NULL, CGRectMake(center.x - endR, center.y - endR, endR * 2, endR * 2));
        ring.path = p1;

        CFTimeInterval delay = i * 0.075;
        CFTimeInterval dur = 0.68 + i * 0.08;

        CABasicAnimation *pathAnim = [CABasicAnimation animationWithKeyPath:@"path"];
        pathAnim.fromValue = (__bridge id)p0;
        pathAnim.toValue = (__bridge id)p1;
        pathAnim.duration = dur;
        pathAnim.timingFunction = easeOut;

        CAKeyframeAnimation *opAnim = [CAKeyframeAnimation animationWithKeyPath:@"opacity"];
        opAnim.values = @[ @0.0, @0.92, @0.45, @0.0 ];
        opAnim.keyTimes = @[ @0.0, @0.10, @0.55, @1.0 ];
        opAnim.duration = dur;
        opAnim.timingFunction = easeOut;

        CABasicAnimation *lwAnim = [CABasicAnimation animationWithKeyPath:@"lineWidth"];
        lwAnim.fromValue = @(ring.lineWidth * 1.4);
        lwAnim.toValue = @(1.0);
        lwAnim.duration = dur;
        lwAnim.timingFunction = easeOut;

        CAAnimationGroup *grp = [CAAnimationGroup animation];
        grp.animations = @[ pathAnim, opAnim, lwAnim ];
        grp.duration = dur;
        grp.beginTime = now + delay;
        grp.fillMode = kCAFillModeBoth;
        grp.removedOnCompletion = YES;

        [host.layer addSublayer:ring];
        [ring addAnimation:grp forKey:@"bhRipple"];

        CGPathRelease(p0);
        CGPathRelease(p1);
    }
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(1.05 * NSEC_PER_SEC)), dispatch_get_main_queue(),
        ^{ [host removeFromSuperview]; });
}

- (BOOL)acceptsFirstMouse:(NSEvent *)ev {
    return YES;
}

- (void)mouseDown:(NSEvent *)ev {
    if (self.overlayMode && self.onBackdropClick) {
        NSPoint pt = [self convertPoint:ev.locationInWindow fromView:nil];
        for (NSView *sub in self.subviews) {
            if (!sub.hidden && [sub isKindOfClass:[NSVisualEffectView class]] && NSPointInRect(pt, sub.frame)) return;
        }
        self.onBackdropClick();
    }
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender {
    return NSDragOperationCopy;
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender {
    NSArray<NSURL *> *urls =
        [[sender draggingPasteboard] readObjectsForClasses:@[ [NSURL class] ]
                                                   options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
    NSMutableArray<NSString *> *wdgts = [NSMutableArray array];
    for (NSURL *u in urls)
        if ([[u.path.pathExtension lowercaseString] isEqualToString:@"wdgt"]) [wdgts addObject:u.path];
    if (wdgts.count && self.onDropWidgets) {
        self.onDropWidgets(wdgts);
        return YES;
    }
    return NO;
}

@end

// ---- Borderless overlay window that still becomes key (for Esc + typing in widgets) ----
@interface BHOverlayWindow : NSWindow
@property(copy) void (^onEscape)(void);
@property(copy) void (^onBlankClick)(void);
@end

@implementation BHOverlayWindow

- (BOOL)canBecomeKeyWindow {
    return YES;
}

- (BOOL)canBecomeMainWindow {
    return YES;
}

- (void)cancelOperation:(id)sender {
    if (self.onEscape) self.onEscape();
}

- (void)keyDown:(NSEvent *)ev {
    if (ev.keyCode == 53 && self.onEscape) {
        self.onEscape();
        return;
    }
    [super keyDown:ev];
}

// A click beside all widgets closes the overlay (or the widget bar); a widget as large as the screen counts as
// beside, except for its controls.
- (void)sendEvent:(NSEvent *)ev {
    if (ev.type == NSEventTypeLeftMouseDown && self.onBlankClick) {
        NSPoint p = ev.locationInWindow;
        NSView *hit = [self.contentView hitTest:p];
        if (hit == self.contentView) {
            self.onBlankClick();
            return;
        }
        // Check if click landed on a full-canvas edge widget (e.g. Christmas Lights 2) outside its corner controls
        BHWidgetCard *card = nil;
        for (NSView *v = hit; v && v != self.contentView; v = v.superview) {
            if ([v isKindOfClass:[BHWidgetCard class]]) {
                card = (BHWidgetCard *)v;
                break;
            }
        }
        if (card && card.fullCanvas) {
            NSRect b = self.contentView.bounds;
            BOOL inBottomRightControls = (p.x >= b.size.width - 460 && p.y <= 360);
            BOOL inTopLeftClose = (p.x <= 60 && p.y >= b.size.height - 60);
            if (!inBottomRightControls && !inTopLeftClose) {
                self.onBlankClick();
                return;
            }
        }
    }
    [super sendEvent:ev];
}

@end

// ---- Main Panel Controller ----
@interface BHPanelController : NSObject <NSApplicationDelegate, NSWindowDelegate, BHPanelHostDelegate>
@property(strong) NSWindow *window;
@property(strong) BHCanvasView *canvas;
@property(strong) NSVisualEffectView *widgetBar;
@property(strong) NSScrollView *barScroll;
@property(strong) NSView *barContent;
@property(strong) NSButton *plusBtn;
@property(strong) NSButton *modeBtn;
@property(strong) NSTextField *emptyHint;
@property(strong) NSMutableArray<BHWidgetCard *> *cards;
@property(strong) NSMutableArray<NSString *> *pendingOpen;
@property(assign) BOOL overlayMode;
@property(assign) BOOL barOpen;
@property(strong) NSTask *ppcHostTask;
@property(strong) NSFileHandle *ppcHostStdin;
@end

@implementation BHPanelController

- (NSInteger)preferredPPCWindowLevelForManage:(BOOL)manage {
    // Overlay sits at NSStatusWindowLevel + 1 (above the Dock at level 20).
    // In edit/manage mode, place PPC windows just behind the translucent overlay so BHWidgetCard captures drags & close
    // clicks.
    if (self.overlayMode) return manage ? NSStatusWindowLevel : (NSStatusWindowLevel + 2);
    return NSNormalWindowLevel + 1;
}

// Starts the program that runs widgets with PowerPC plug-ins (widgethost.py under PowerPC Python), if it isn't
// running.
- (void)ensurePPCHostRunning {
    if (self.ppcHostTask.isRunning) return;
    NSString *root = behistunRoot();
    NSString *hostPy = [[NSBundle mainBundle] pathForResource:@"widgethost" ofType:@"py"];
    if (!hostPy) hostPy = [root stringByAppendingPathComponent:@"tools/widgethost.py"];
    NSString *rpython = [root stringByAppendingPathComponent:@"rpython"];
    if (![[NSFileManager defaultManager] isExecutableFileAtPath:rpython]) return;

    NSTask *t = [[NSTask alloc] init];
    t.launchPath = rpython;
    t.arguments = @[ hostPy ];
    NSMutableDictionary *env = [NSMutableDictionary dictionaryWithDictionary:NSProcessInfo.processInfo.environment];
    [env addEntriesFromDictionary:globalSettings()];
    env[@"PPCX_UI_ELEMENT"] = @"1";
    env[@"PYTHONUNBUFFERED"] = @"1";
    // (Leopard's Python, and so its WebKit: scripts/rpython)
    if (widgetsFromLeopard()) env[@"BEHISTUN_PY25"] = @"1";
    t.environment = env;
    NSPipe *inPipe = [NSPipe pipe];
    t.standardInput = inPipe;
    self.ppcHostStdin = inPipe.fileHandleForWriting;
    self.ppcHostTask = t;
    for (BHWidgetCard *c in self.cards) c.ppcOpened = NO;
    @try {
        [t launch];
    } @catch (NSException *e) {}
}

- (void)sendPPCHostJSON:(NSDictionary *)msg {
    if (![msg[@"op"] isEqualToString:@"quit"] && ![msg[@"op"] isEqualToString:@"close"] &&
        ![msg[@"op"] isEqualToString:@"hide"]) {
        [self ensurePPCHostRunning];
    }
    if (!self.ppcHostStdin || !self.ppcHostTask.isRunning) return;
    NSData *json = [NSJSONSerialization dataWithJSONObject:msg options:0 error:nil];
    if (!json) return;
    NSMutableData *line = [NSMutableData dataWithData:json];
    [line appendBytes:"\n" length:1];
    @try {
        [self.ppcHostStdin writeData:line];
    } @catch (NSException *e) {}
}

// Opens the panel with the widgets of last time and those just opened. Without a Mac OS X subsystem it says so and
// quits.
- (void)applicationDidFinishLaunching:(NSNotification *)note {
    NSFileManager *fm = [NSFileManager defaultManager];
    BOOL have = NO;
    for (NSString *t in @[ @"", @"Leopard/" ])
        have |= [fm fileExistsAtPath:[behistunRoot()
                                         stringByAppendingFormat:@"/%@System/Library/Frameworks/Carbon.framework", t]];
    if (!have) {  // a double-clicked widget: the Launcher doesn't offer the Panel then
        NSAlert *al = [[NSAlert alloc] init];
        al.messageText = @"Behistun Panel needs a PowerPC Mac OS X subsystem";
        al.informativeText =
            @"Install Behistun Subsystem for 32-bit or 64-bit PowerPC Mac OS X using Behistun Setup in Behistun Launcher. The Dashboard widget support comes with it.";
        // (not terminate: that would save an empty list of open widgets)
        [NSApp activateIgnoringOtherApps:YES];
        [al runModal];
        exit(0);
    }
    self.cards = [NSMutableArray array];
    NSString *savedMode = [[NSUserDefaults standardUserDefaults] stringForKey:kPrefMode];
    self.overlayMode = ![savedMode isEqualToString:@"windowed"];

    [self buildMenus];
    [self buildWindowForMode:self.overlayMode];
    [self restoreSavedWidgets];
    if (self.pendingOpen.count) {
        [self importAndOpenWidgets:self.pendingOpen];
        [self.pendingOpen removeAllObjects];
    }
    [self refreshWidgetBar];
    [self showPanel];
}

- (BOOL)applicationShouldHandleReopen:(NSApplication *)app hasVisibleWindows:(BOOL)flag {
    [self showPanel];
    return YES;
}

- (void)applicationWillTerminate:(NSNotification *)note {
    [self saveOpenWidgets];
    for (BHWidgetCard *c in self.cards) [c teardown];
    if (self.ppcHostTask.isRunning) {
        [self sendPPCHostJSON:@{@"op" : @"quit"}];
        [self.ppcHostTask terminate];
    }
}

- (void)application:(NSApplication *)app openFiles:(NSArray<NSString *> *)filenames {
    if (!self.cards) {
        if (!self.pendingOpen) self.pendingOpen = [NSMutableArray array];
        [self.pendingOpen addObjectsFromArray:filenames];
    } else {
        [self importAndOpenWidgets:filenames];
    }
    [app replyToOpenOrPrint:NSApplicationDelegateReplySuccess];
}

// The menu bar.
- (void)buildMenus {
    NSMenu *mb = [[NSMenu alloc] init];
    NSMenuItem *appItem = [[NSMenuItem alloc] init];
    NSMenu *appMenu = [[NSMenu alloc] initWithTitle:@"Behistun Panel"];
    [appMenu addItemWithTitle:@"About Behistun Panel" action:@selector(showAbout:) keyEquivalent:@""];
    [appMenu addItemWithTitle:@"Behistun on GitHub\u2026" action:@selector(openGitHub:) keyEquivalent:@""];
    [appMenu addItem:[NSMenuItem separatorItem]];
    [appMenu addItemWithTitle:@"Hide Behistun Panel" action:@selector(hidePanel:) keyEquivalent:@"h"];
    [appMenu addItemWithTitle:@"Quit Behistun Panel" action:@selector(terminate:) keyEquivalent:@"q"];
    appItem.submenu = appMenu;
    [mb addItem:appItem];

    NSMenuItem *fileItem = [[NSMenuItem alloc] init];
    NSMenu *fileMenu = [[NSMenu alloc] initWithTitle:@"File"];
    [fileMenu addItemWithTitle:@"Add Widget…" action:@selector(addWidgetDialog:) keyEquivalent:@"o"];
    [fileMenu addItemWithTitle:@"Manage Widgets" action:@selector(toggleWidgetBar:) keyEquivalent:@"m"];
    [fileMenu addItemWithTitle:@"Open Widgets Folder" action:@selector(openWidgetsFolder:) keyEquivalent:@""];
    fileItem.submenu = fileMenu;
    [mb addItem:fileItem];

    NSMenuItem *editItem = [[NSMenuItem alloc] init];
    NSMenu *editMenu = [[NSMenu alloc] initWithTitle:@"Edit"];
    [editMenu addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
    [editMenu addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
    [editMenu addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
    [editMenu addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];
    editItem.submenu = editMenu;
    [mb addItem:editItem];

    NSMenuItem *viewItem = [[NSMenuItem alloc] init];
    NSMenu *viewMenu = [[NSMenu alloc] initWithTitle:@"View"];
    [viewMenu addItemWithTitle:@"Overlay Mode (Snow Leopard Style)"
                        action:@selector(switchToOverlay:)
                 keyEquivalent:@"1"];
    [viewMenu addItemWithTitle:@"Windowed / Space Mode (Mojave Style)"
                        action:@selector(switchToWindowed:)
                 keyEquivalent:@"2"];
    [viewMenu addItem:[NSMenuItem separatorItem]];
    NSMenuItem *fs = [[NSMenuItem alloc] initWithTitle:@"Enter Full Screen"
                                                action:@selector(toggleFullScreen:)
                                         keyEquivalent:@"f"];
    fs.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagControl;
    [viewMenu addItem:fs];
    viewItem.submenu = viewMenu;
    [mb addItem:viewItem];

    NSApp.mainMenu = mb;
}

// Makes the window anew, as an overlay over the whole screen or as an ordinary window, and puts the open widgets
// back into it.
- (void)buildWindowForMode:(BOOL)overlay {
    self.overlayMode = overlay;
    [[NSUserDefaults standardUserDefaults] setObject:overlay ? @"overlay" : @"windowed" forKey:kPrefMode];

    // Preserve existing cards while rebuilding window chrome
    NSArray<BHWidgetCard *> *existing = [self.cards copy];
    for (BHWidgetCard *c in existing) [c removeFromSuperview];
    if (self.window) {
        [self.window orderOut:nil];
        self.window = nil;
    }

    NSScreen *scr = [NSScreen mainScreen] ?: NSScreen.screens.firstObject;
    NSRect sf = scr ? scr.frame : NSMakeRect(0, 0, 1440, 900);

    NSWindow *w = nil;
    if (overlay) {
        BHOverlayWindow *ow = [[BHOverlayWindow alloc] initWithContentRect:sf
                                                                 styleMask:NSWindowStyleMaskBorderless
                                                                   backing:NSBackingStoreBuffered
                                                                     defer:NO];
        ow.opaque = NO;
        ow.backgroundColor = [NSColor clearColor];
        // Above kCGDockWindowLevel (20) so the Dock never overlaps the Overlay or Widget Bar
        ow.level = NSStatusWindowLevel + 1;
        ow.collectionBehavior =
            NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary;
        ow.hasShadow = NO;
        __weak typeof(self) ws = self;
        ow.onEscape = ^{ [ws hidePanel:nil]; };
        ow.onBlankClick = ^{
          if (ws.barOpen)
              [ws toggleWidgetBar:nil];
          else
              [ws hidePanel:nil];
        };
        w = ow;
    } else {
        NSRect wf = NSMakeRect(round(NSMidX(sf) - 580), round(NSMidY(sf) - 370), 1160, 740);
        w = [[NSWindow alloc] initWithContentRect:wf
                                        styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                  NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                                          backing:NSBackingStoreBuffered
                                            defer:NO];
        w.title = @"Behistun Panel";
        w.minSize = NSMakeSize(640, 420);
        w.collectionBehavior = NSWindowCollectionBehaviorFullScreenPrimary;
    }
    w.delegate = self;
    w.releasedWhenClosed = NO;
    self.window = w;

    BHCanvasView *cv = [[BHCanvasView alloc] initWithFrame:w.contentView.bounds];
    cv.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    cv.overlayMode = overlay;
    __weak typeof(self) ws = self;
    cv.onBackdropClick = ^{
      if (ws.barOpen)
          [ws toggleWidgetBar:nil];
      else
          [ws hidePanel:nil];
    };
    cv.onDropWidgets = ^(NSArray<NSString *> *paths) { [ws importAndOpenWidgets:paths]; };
    w.contentView = cv;
    self.canvas = cv;

    // Empty hint label
    NSTextField *hint = [NSTextField
        labelWithString:@"Click (+) in the bottom-left corner or drag a .wdgt file here to add Dashboard widgets."];
    hint.textColor = [NSColor colorWithWhite:1.0 alpha:0.65];
    hint.font = [NSFont systemFontOfSize:14 weight:NSFontWeightMedium];
    hint.alignment = NSTextAlignmentCenter;
    hint.frame = NSMakeRect(40, round(cv.bounds.size.height / 2) - 12, cv.bounds.size.width - 80, 24);
    hint.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin | NSViewMaxYMargin;
    [cv addSubview:hint];
    self.emptyHint = hint;

    // Re-attach existing cards, clamping origins inside the new canvas bounds
    for (BHWidgetCard *c in existing) {
        if (c.fullCanvas) {
            c.frame = cv.bounds;
        } else {
            NSRect cf = c.frame;
            CGFloat maxX = MAX(20.0, cv.bounds.size.width - cf.size.width - 20.0);
            CGFloat maxY = MAX(150.0, cv.bounds.size.height - cf.size.height - 20.0);
            cf.origin.x = MIN(MAX(20.0, cf.origin.x), maxX);
            cf.origin.y = MIN(MAX(150.0, cf.origin.y), maxY);
            c.frame = cf;
        }
        [cv addSubview:c];
        [c setManageMode:self.barOpen];
        [c syncPPCLevel];
        [c syncPPCPosition];
    }

    // Bottom Widget Bar drawer (slides smoothly up from y = -kWidgetBarHeight to y = 0)
    CGFloat barY = self.barOpen ? 0.0 : -kWidgetBarHeight;
    NSVisualEffectView *bar =
        [[NSVisualEffectView alloc] initWithFrame:NSMakeRect(0, barY, cv.bounds.size.width, kWidgetBarHeight)];
    bar.material = NSVisualEffectMaterialHUDWindow;
    bar.blendingMode = NSVisualEffectBlendingModeWithinWindow;
    bar.state = NSVisualEffectStateActive;
    bar.autoresizingMask = NSViewWidthSizable | NSViewMaxYMargin;
    bar.hidden = !self.barOpen;
    [cv addSubview:bar];
    self.widgetBar = bar;

    NSScrollView *sv = [[NSScrollView alloc] initWithFrame:NSMakeRect(76, 8, bar.bounds.size.width - 246, 130)];
    sv.drawsBackground = NO;
    sv.hasHorizontalScroller = YES;
    sv.hasVerticalScroller = NO;
    sv.autohidesScrollers = NO;
    sv.scrollerStyle = NSScrollerStyleLegacy;
    sv.scrollerKnobStyle = NSScrollerKnobStyleLight;
    sv.horizontalScroller.hidden = NO;
    sv.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    NSView *bc = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 600, 106)];
    sv.documentView = bc;
    [bar addSubview:sv];
    self.barScroll = sv;
    self.barContent = bc;

    NSButton *addBtn = [NSButton buttonWithTitle:@"Add .wdgt…" target:self action:@selector(addWidgetDialog:)];
    addBtn.bezelStyle = NSBezelStyleRounded;
    addBtn.frame = NSMakeRect(bar.bounds.size.width - 150, 66, 130, 32);
    addBtn.autoresizingMask = NSViewMinXMargin | NSViewMinYMargin;
    [bar addSubview:addBtn];

    // Classic bottom-left (+) button (rotates 45 deg around its center into (x) when bar opens)
    NSButton *plus = [[NSButton alloc] initWithFrame:NSMakeRect(18, 18, 42, 42)];
    plus.bordered = NO;
    plus.wantsLayer = YES;
    plus.layer.cornerRadius = 21;
    plus.layer.backgroundColor = [NSColor colorWithWhite:0.15 alpha:0.85].CGColor;
    plus.layer.borderColor = [NSColor colorWithWhite:1.0 alpha:0.55].CGColor;
    plus.layer.borderWidth = 1.5;
    plus.image = [NSImage imageWithSystemSymbolName:@"plus" accessibilityDescription:@"Manage Widgets"];
    plus.contentTintColor = [NSColor whiteColor];
    plus.toolTip = @"Add or remove widgets";
    plus.target = self;
    plus.action = @selector(toggleWidgetBar:);
    plus.autoresizingMask = NSViewMaxXMargin | NSViewMaxYMargin;
    if (self.barOpen) {
        CATransform3D t = CATransform3DMakeTranslation(21, 21, 0);
        t = CATransform3DRotate(t, -M_PI_4, 0, 0, 1);
        t = CATransform3DTranslate(t, -21, -21, 0);
        plus.layer.transform = t;
    }
    [cv addSubview:plus];
    self.plusBtn = plus;

    // Bottom-right Mode toggle pill (high-contrast HUD style)
    NSButton *mb = [[NSButton alloc] initWithFrame:NSMakeRect(cv.bounds.size.width - 166, 20, 146, 32)];
    mb.bordered = NO;
    mb.wantsLayer = YES;
    mb.layer.cornerRadius = 16;
    mb.layer.backgroundColor = [NSColor colorWithWhite:0.15 alpha:0.85].CGColor;
    mb.layer.borderColor = [NSColor colorWithWhite:1.0 alpha:0.55].CGColor;
    mb.layer.borderWidth = 1.5;
    mb.attributedTitle =
        [[NSAttributedString alloc] initWithString:(overlay ? @"Windowed Mode" : @"Overlay Mode")
                                        attributes:@{
                                            NSForegroundColorAttributeName : [NSColor whiteColor],
                                            NSFontAttributeName : [NSFont systemFontOfSize:12 weight:NSFontWeightMedium]
                                        }];
    mb.target = self;
    mb.action = @selector(toggleMode:);
    mb.autoresizingMask = NSViewMinXMargin | NSViewMaxYMargin;
    mb.toolTip = overlay ? @"Switch to Windowed / Fullscreen Space mode" : @"Switch to Overlay mode";
    [cv addSubview:mb];
    self.modeBtn = mb;

    [self updateEmptyHint];
    [self refreshWidgetBar];
}

- (void)updateEmptyHint {
    self.emptyHint.hidden = (self.cards.count > 0);
}

- (void)showPanel {
    [NSApp activateIgnoringOtherApps:YES];
    if (self.overlayMode) {
        self.window.alphaValue = 0.0;
        [self.window makeKeyAndOrderFront:nil];
        dispatch_async(dispatch_get_main_queue(), ^{
          [NSAnimationContext runAnimationGroup:^(NSAnimationContext *ctx) {
            ctx.duration = 0.22;
            ctx.timingFunction = [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseOut];
            self.window.animator.alphaValue = 1.0;
          }];
        });
    } else {
        self.window.alphaValue = 1.0;
        [self.window makeKeyAndOrderFront:nil];
    }
    for (BHWidgetCard *c in self.cards) [c notifyShow:YES];
}

- (void)hidePanel:(id)sender {
    for (BHWidgetCard *c in self.cards) [c notifyShow:NO];
    [self.window orderOut:nil];
    [NSApp hide:nil];
}

- (void)switchToOverlay:(id)sender {
    if (!self.overlayMode) {
        [self buildWindowForMode:YES];
        [self showPanel];
    }
}

- (void)switchToWindowed:(id)sender {
    if (self.overlayMode) {
        [self buildWindowForMode:NO];
        [self showPanel];
    }
}

- (void)toggleMode:(id)sender {
    [self buildWindowForMode:!self.overlayMode];
    [self showPanel];
}

// Slides the bar with the installed widgets in or out; while it is out, widgets can be closed.
- (void)toggleWidgetBar:(id)sender {
    self.barOpen = !self.barOpen;
    if (self.barOpen) {
        [self refreshWidgetBar];
        self.widgetBar.hidden = NO;
        NSRect startF = self.widgetBar.frame;
        if (startF.origin.y >= 0) {
            startF.origin.y = -kWidgetBarHeight;
            self.widgetBar.frame = startF;
        }
    }

    NSRect targetBarF =
        NSMakeRect(0, self.barOpen ? 0.0 : -kWidgetBarHeight, self.canvas.bounds.size.width, kWidgetBarHeight);
    BOOL opening = self.barOpen;

    // Smooth slide-up / slide-down of the bottom Widget Bar
    [NSAnimationContext
        runAnimationGroup:^(NSAnimationContext *ctx) {
          ctx.duration = 0.28;
          ctx.timingFunction = [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseInEaseOut];
          self.widgetBar.animator.frame = targetBarF;
        }
        completionHandler:^{
          if (!self.barOpen) self.widgetBar.hidden = YES;
        }];

    // Smooth 45-degree rotation of (+) around its center (21, 21) into (x)
    CATransform3D rotX = CATransform3DMakeTranslation(21, 21, 0);
    rotX = CATransform3DRotate(rotX, -M_PI_4, 0, 0, 1);
    rotX = CATransform3DTranslate(rotX, -21, -21, 0);
    CABasicAnimation *rot = [CABasicAnimation animationWithKeyPath:@"transform"];
    rot.fromValue = [NSValue valueWithCATransform3D:(opening ? CATransform3DIdentity : rotX)];
    rot.toValue = [NSValue valueWithCATransform3D:(opening ? rotX : CATransform3DIdentity)];
    rot.duration = 0.25;
    rot.timingFunction = [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseInEaseOut];
    self.plusBtn.layer.transform = opening ? rotX : CATransform3DIdentity;
    [self.plusBtn.layer addAnimation:rot forKey:@"plusSpin"];

    for (BHWidgetCard *c in self.cards) [c setManageMode:self.barOpen];
    if (self.barOpen) {
        [NSApp activateIgnoringOtherApps:YES];
        [self.window makeKeyAndOrderFront:nil];
    }
}

// The paths of all installed widgets, each name once: the user's first, then the Mac's, then the subsystems'.
- (NSArray<NSString *> *)installedWidgets {
    NSMutableArray<NSString *> *res = [NSMutableArray array];
    NSMutableSet<NSString *> *seen = [NSMutableSet set];
    NSFileManager *fm = [NSFileManager defaultManager];
    BOOL leo = widgetsFromLeopard();  // the chosen subsystem's, then what only the other one has
    NSArray<NSString *> *dirs = @[
        userWidgetsDir(),
        @"/Library/Widgets",
        [behistunRoot() stringByAppendingPathComponent:leo ? @"Leopard/Library/Widgets" : @"Library/Widgets"],
        [behistunRoot() stringByAppendingPathComponent:leo ? @"Library/Widgets" : @"Leopard/Library/Widgets"],
        [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Application Support/Behistun/Widgets"],
    ];
    for (NSString *d in dirs) {
        for (NSString *item in [fm contentsOfDirectoryAtPath:d error:nil] ?: @[]) {
            if (![[item.pathExtension lowercaseString] isEqualToString:@"wdgt"]) continue;
            NSString *full = [d stringByAppendingPathComponent:item];
            NSString *canon = [full stringByResolvingSymlinksInPath];
            if ([seen containsObject:item] || [seen containsObject:canon]) continue;
            // Snow Leopard's plug-ins are for Intel only (Dictionary, Address Book, iTunes): Leopard's work
            NSString *other = [dirs[3] stringByAppendingPathComponent:item];
            if (d == dirs[2] && !bhWidgetNeedsPPC(full, readWidgetPlist(full)) &&
                bhWidgetNeedsPPC(other, readWidgetPlist(other)))
                full = other;
            [seen addObject:item];
            [seen addObject:canon];
            [res addObject:full];
        }
    }
    [res sortUsingSelector:@selector(localizedCaseInsensitiveCompare:)];
    return res;
}

// Fills the bar with the icons of the installed widgets.
- (void)refreshWidgetBar {
    if (!self.barContent) return;
    for (NSView *v in [self.barContent.subviews copy]) [v removeFromSuperview];
    NSArray<NSString *> *wdgts = [self installedWidgets];
    CGFloat x = 8;
    for (NSString *path in wdgts) {
        NSDictionary *info = readWidgetPlist(path);
        NSString *name = info[@"CFBundleDisplayName"] ?: info[@"CFBundleName"] ?: path.lastPathComponent.stringByDeletingPathExtension;
        NSView *tile = [[NSView alloc] initWithFrame:NSMakeRect(x, 6, 90, 96)];

        NSButton *ib = [[NSButton alloc] initWithFrame:NSMakeRect(0, 0, 90, 96)];
        ib.bordered = NO;
        NSImage *ic = widgetIcon(path);
        ic.size = NSMakeSize(60, 60);
        ib.image = ic;
        ib.imagePosition = NSImageAbove;
        ib.title = @"";
        ib.toolTip = [NSString stringWithFormat:@"Open %@", name];
        ib.target = self;
        ib.action = @selector(barWidgetClicked:);
        objc_setAssociatedObject(ib, "wdgtPath", path, OBJC_ASSOCIATION_COPY_NONATOMIC);
        [tile addSubview:ib];

        NSTextField *lbl = [NSTextField labelWithString:name];
        lbl.frame = NSMakeRect(0, 2, 90, 24);
        lbl.font = [NSFont systemFontOfSize:11];
        lbl.textColor = [NSColor whiteColor];
        lbl.alignment = NSTextAlignmentCenter;
        lbl.lineBreakMode = NSLineBreakByTruncatingTail;
        [tile addSubview:lbl];

        [self.barContent addSubview:tile];
        x += 98;
    }
    self.barContent.frame = NSMakeRect(0, 0, MAX(x + 12, self.barScroll.bounds.size.width), 104);
    [self.barScroll reflectScrolledClipView:self.barScroll.contentView];
    [self.barScroll.horizontalScroller setNeedsDisplay:YES];
}

- (void)barWidgetClicked:(NSButton *)sender {
    NSString *path = objc_getAssociatedObject(sender, "wdgtPath");
    if (path) [self openWidgetAtPath:path origin:NSMakePoint(-1, -1) animated:YES];
}

- (void)addWidgetDialog:(id)sender {
    NSOpenPanel *op = [NSOpenPanel openPanel];
    op.canChooseFiles = YES;
    op.canChooseDirectories = NO;
    op.allowsMultipleSelection = YES;
    op.treatsFilePackagesAsDirectories = NO;
    op.message = @"Choose one or more Dashboard widgets (.wdgt) to add to Behistun Panel.";
    if ([op runModal] == NSModalResponseOK) {
        NSMutableArray<NSString *> *paths = [NSMutableArray array];
        for (NSURL *u in op.URLs)
            if ([[u.path.pathExtension lowercaseString] isEqualToString:@"wdgt"]) [paths addObject:u.path];
        [self importAndOpenWidgets:paths];
    }
}

- (void)showAbout:(id)sender {
    NSMutableParagraphStyle *ps = [NSMutableParagraphStyle new];
    ps.alignment = NSTextAlignmentCenter;
    NSAttributedString *credits = [[NSAttributedString alloc]
        initWithString:@"https://github.com/pf67j9nwfh-web/Behistun"
            attributes:@{
                NSLinkAttributeName : [NSURL URLWithString:@"https://github.com/pf67j9nwfh-web/Behistun"],
                NSFontAttributeName : [NSFont systemFontOfSize:11],
                NSParagraphStyleAttributeName : ps
            }];
    [NSApp orderFrontStandardAboutPanelWithOptions:@{NSAboutPanelOptionCredits : credits}];
}

- (void)openGitHub:(id)sender {
    [[NSWorkspace sharedWorkspace] openURL:[NSURL URLWithString:@"https://github.com/pf67j9nwfh-web/Behistun"]];
}

- (void)openWidgetsFolder:(id)sender {
    [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:userWidgetsDir()]];
}

- (void)importAndOpenWidgets:(NSArray<NSString *> *)paths {
    NSFileManager *fm = [NSFileManager defaultManager];
    NSString *destDir = userWidgetsDir();
    for (NSString *p in paths) {
        NSString *dst = [destDir stringByAppendingPathComponent:p.lastPathComponent];
        if (![p hasPrefix:destDir] && ![fm fileExistsAtPath:dst]) { [fm copyItemAtPath:p toPath:dst error:nil]; }
        [self openWidgetAtPath:[fm fileExistsAtPath:dst] ? dst : p origin:NSMakePoint(-1, -1) animated:YES];
    }
    [self refreshWidgetBar];
}

// Opens a widget at orig, or at the next free place if that is negative. One with a plug-in opens only once.
- (void)openWidgetAtPath:(NSString *)path origin:(NSPoint)orig animated:(BOOL)animated {
    if (![[NSFileManager defaultManager] fileExistsAtPath:path]) return;
    NSDictionary *info = readWidgetPlist(path);
    NSString *plugin = info[@"Plugin"];
    if (plugin.length > 0) {
        for (BHWidgetCard *existing in self.cards) {
            if (existing.isPPCPlugin && [existing.wdgtPath isEqualToString:path]) return;
        }
    }
    CGFloat w = info[@"Width"] ? [info[@"Width"] doubleValue] : 0.0;
    CGFloat h = info[@"Height"] ? [info[@"Height"] doubleValue] : 0.0;
    if (w < 60 || h < 40) {
        NSImage *def = [[NSImage alloc] initWithContentsOfFile:[path stringByAppendingPathComponent:@"Default.png"]];
        if (def && def.size.width >= 60 && def.size.height >= 40) {
            if (w < 60) w = def.size.width;
            if (h < 40) h = def.size.height;
        }
        if (w < 60) w = 300;
        if (h < 40) h = 200;
    }

    if (orig.x < 0 || orig.y < 0) {
        NSUInteger idx = self.cards.count;
        CGFloat col = (idx % 3) * 340.0, row = ((idx / 3) % 3) * 240.0;
        CGFloat baseX = MAX(60.0, round(self.canvas.bounds.size.width / 2 - 460.0));
        CGFloat baseY = MAX(180.0, round(self.canvas.bounds.size.height - h - 100.0));
        orig =
            NSMakePoint(MIN(baseX + col, MAX(40.0, self.canvas.bounds.size.width - w - 40.0)), MAX(160.0, baseY - row));
    }
    BHWidgetCard *card = [[BHWidgetCard alloc] initWithWidgetPath:path
                                                            frame:NSMakeRect(orig.x, orig.y, w, h)
                                                         delegate:self];
    [self.canvas addSubview:card positioned:NSWindowBelow relativeTo:self.widgetBar];
    [card setManageMode:self.barOpen];
    [self.cards addObject:card];
    [card notifyShow:YES];

    if (animated) {
        NSPoint center = NSMakePoint(NSMidX(card.frame), NSMidY(card.frame));
        [self.canvas playWaterRippleAtPoint:center baseRadius:MAX(w, h) * 0.45];

        // Classic Dashboard drop-in elastic scale bounce
        CAKeyframeAnimation *pop = [CAKeyframeAnimation animationWithKeyPath:@"transform.scale"];
        pop.values = @[ @0.78, @1.05, @0.99, @1.0 ];
        pop.keyTimes = @[ @0.0, @0.55, @0.82, @1.0 ];
        pop.duration = 0.36;
        pop.timingFunction = [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseOut];

        CABasicAnimation *fade = [CABasicAnimation animationWithKeyPath:@"opacity"];
        fade.fromValue = @0.0;
        fade.toValue = @1.0;
        fade.duration = 0.22;

        // Animate around card center without disturbing frame
        card.layer.anchorPoint = CGPointMake(0.5, 0.5);
        card.layer.position = center;
        [card.layer addAnimation:pop forKey:@"bhPop"];
        [card.layer addAnimation:fade forKey:@"bhFade"];
    }

    [self updateEmptyHint];
    [self saveOpenWidgets];
}

- (void)stopPPCHost {
    if (self.ppcHostTask.isRunning) {
        [self sendPPCHostJSON:@{@"op" : @"quit"}];
        NSTask *t = self.ppcHostTask;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.35 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
          if (t.isRunning) [t terminate];
        });
    }
    self.ppcHostTask = nil;
    self.ppcHostStdin = nil;
}

- (void)cardDidRequestClose:(BHWidgetCard *)card {
    [card teardown];
    [card removeFromSuperview];
    [self.cards removeObject:card];
    BOOL anyPPC = NO;
    for (BHWidgetCard *c in self.cards)
        if (c.isPPCPlugin) {
            anyPPC = YES;
            break;
        }
    if (!anyPPC) [self stopPPCHost];
    [self updateEmptyHint];
    [self saveOpenWidgets];
}

- (void)cardDidMove:(BHWidgetCard *)card {
    [self saveOpenWidgets];
}

- (void)cardDidClickBackdrop:(BHWidgetCard *)card {
    if (!self.overlayMode) return;
    if (self.barOpen)
        [self toggleWidgetBar:nil];
    else
        [self hidePanel:nil];
}

- (void)cardDidFocus:(BHWidgetCard *)card {
    if (!card || card.fullCanvas || !self.canvas) return;
    if (self.widgetBar && self.widgetBar.superview == self.canvas) {
        [self.canvas addSubview:card positioned:NSWindowBelow relativeTo:self.widgetBar];
    } else {
        [self.canvas addSubview:card positioned:NSWindowAbove relativeTo:nil];
    }
    [self.cards removeObject:card];
    [self.cards addObject:card];
}

- (void)windowDidMove:(NSNotification *)note {
    for (BHWidgetCard *c in self.cards) [c syncPPCPosition];
}

- (void)windowDidResize:(NSNotification *)note {
    for (BHWidgetCard *c in self.cards) [c syncPPCPosition];
}

- (void)windowWillClose:(NSNotification *)note {
    for (BHWidgetCard *c in self.cards) [c notifyShow:NO];
}

- (void)saveOpenWidgets {
    NSMutableArray *arr = [NSMutableArray array];
    for (BHWidgetCard *c in self.cards) {
        [arr addObject:@{@"path" : c.wdgtPath, @"x" : @(c.frame.origin.x), @"y" : @(c.frame.origin.y)}];
    }
    [[NSUserDefaults standardUserDefaults] setObject:arr forKey:kPrefOpenWidgets];
    [[NSUserDefaults standardUserDefaults] synchronize];
}

- (void)restoreSavedWidgets {
    NSArray *arr = [[NSUserDefaults standardUserDefaults] arrayForKey:kPrefOpenWidgets];
    for (NSDictionary *d in arr ?: @[]) {
        if ([d isKindOfClass:[NSDictionary class]] && [d[@"path"] isKindOfClass:[NSString class]]) {
            [self openWidgetAtPath:d[@"path"]
                            origin:NSMakePoint([d[@"x"] doubleValue], [d[@"y"] doubleValue])
                          animated:NO];
        }
    }
}

@end

int main(int argc, const char *argv[]) {
    // writing to a PowerPC widget host that has just ended fails instead of ending the Panel
    signal(SIGPIPE, SIG_IGN);
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        app.activationPolicy = NSApplicationActivationPolicyRegular;
        BHPanelController *ctrl = [[BHPanelController alloc] init];
        app.delegate = ctrl;
        [app run];
    }
    return 0;
}
