// wins [PID]: on-screen windows (owner, pid, layer, bounds, name if allowed)
import CoreGraphics
import Foundation
let want = CommandLine.arguments.count > 1 ? Int(CommandLine.arguments[1]) : nil
let list = CGWindowListCopyWindowInfo([.optionOnScreenOnly], kCGNullWindowID) as? [[String: Any]] ?? []
for w in list {
    let pid = w[kCGWindowOwnerPID as String] as? Int ?? 0
    if let p = want, p != pid { continue }
    let b = w[kCGWindowBounds as String] as? [String: Any] ?? [:]
    print(pid, w[kCGWindowOwnerName as String] ?? "", "layer", w[kCGWindowLayer as String] ?? "",
          "x", b["X"] ?? "", "y", b["Y"] ?? "", "w", b["Width"] ?? "", "h", b["Height"] ?? "", "name", w[kCGWindowName as String] ?? "")
}
