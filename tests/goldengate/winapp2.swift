// winapp2.swift: winapp that renames its File menu after 4 s; W2_CLEAR=hex clears those tag bits on its 2560x30
// menu bar windows first (W2_ORDEROUT=1 orders them out instead) - which windows does the system bar come from?
import AppKit
typealias GetOwner = @convention(c) (Int32, UInt32, UnsafeMutablePointer<Int32>) -> Int32
typealias GetBounds = @convention(c) (Int32, UInt32, UnsafeMutablePointer<CGRect>) -> Int32
typealias TagsF = @convention(c) (Int32, UInt32, UnsafeMutablePointer<UInt64>, Int32) -> Int32
typealias MainCID = @convention(c) () -> Int32
typealias OrderF = @convention(c) (Int32, UInt32, Int32, UInt32) -> Int32
let sl = dlopen("/System/Library/PrivateFrameworks/SkyLight.framework/SkyLight", RTLD_NOW)
func sym<T>(_ n: String, _ t: T.Type) -> T { unsafeBitCast(dlsym(sl, n)!, to: t) }
let app = NSApplication.shared
app.setActivationPolicy(.regular)
let main = NSMenu()
var items: [NSMenuItem] = []
for t in ["winapp2", "File", "Edit", "Text"] {
    let it = NSMenuItem(title: t, action: nil, keyEquivalent: "")
    let sub = NSMenu(title: t); sub.addItem(NSMenuItem(title: "Item", action: nil, keyEquivalent: ""))
    it.submenu = sub; main.addItem(it); items.append(it)
}
app.mainMenu = main
let w = NSWindow(contentRect: NSRect(x: 200, y: 200, width: 400, height: 300), styleMask: [.titled, .closable], backing: .buffered, defer: false)
w.title = "winapp2 test"
w.makeKeyAndOrderFront(nil)
app.activate(ignoringOtherApps: true)
DispatchQueue.main.asyncAfter(deadline: .now() + 3) {
    let c = sym("SLSMainConnectionID", MainCID.self)()
    let W = UInt32(w.windowNumber)
    for wid in ((W - 40)..<(W + 40)) {
        var o: Int32 = 0; var b = CGRect.zero
        if sym("SLSGetWindowOwner", GetOwner.self)(c, wid, &o) != 0 || o != c { continue }
        if sym("SLSGetWindowBounds", GetBounds.self)(c, wid, &b) != 0 || b.height > 40 { continue }
        if let s = ProcessInfo.processInfo.environment["W2_CLEAR"] {
            var t: [UInt64] = [UInt64(s, radix: 16)!, 0]
            print("clear tags on \(wid) -> \(sym("SLSClearWindowTags", TagsF.self)(c, wid, &t, 64))")
        }
        if ProcessInfo.processInfo.environment["W2_RELEASE"] != nil {
            typealias RelF = @convention(c) (Int32, UInt32) -> Int32
            print("release \(wid) -> \(sym("SLSReleaseWindow", RelF.self)(c, wid))")
        }
        if ProcessInfo.processInfo.environment["W2_ORDEROUT"] != nil {
            print("order out \(wid) -> \(sym("SLSOrderWindow", OrderF.self)(c, wid, 0, 0))")
        }
    }
    fflush(stdout)
}
DispatchQueue.main.asyncAfter(deadline: .now() + 4) { items[1].submenu!.title = "Renamed"; items[1].title = "Renamed"; print("renamed"); fflush(stdout) }
DispatchQueue.main.asyncAfter(deadline: .now() + 14) { app.terminate(nil) }
app.run()
