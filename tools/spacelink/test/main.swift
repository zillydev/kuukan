// Unit tests for SpaceLink's routing (tools/spacelink/Routing.swift), run by `make test`.
import CoreGraphics
import Foundation

var failures = 0
func check(_ ok: Bool, _ name: String, line: Int = #line) {
    if ok {
        print("ok    \(name)")
    } else {
        print("FAIL  \(name) (test/main.swift:\(line))")
        failures += 1
    }
}

func json(_ s: String) -> Data? { s.data(using: .utf8) }

// Config overlay
let defaults = json(#"{"link_router": {"enabled": false, "browser_bundle_id": "com.microsoft.edgemac"}}"#)
check(LinkRouterConfig.load([defaults]) == LinkRouterConfig(enabled: false, browserBundleID: "com.microsoft.edgemac"),
      "config: the defaults")
check(LinkRouterConfig.load([defaults, json(#"{"link_router": {"enabled": true}}"#)])
    == LinkRouterConfig(enabled: true, browserBundleID: "com.microsoft.edgemac"),
      "config: the user's enabled overrides, the default browser stays")
check(LinkRouterConfig.load([defaults, json(#"{"link_router": {"browser_bundle_id": "com.google.Chrome"}}"#)])
    .browserBundleID == "com.google.Chrome", "config: the user's browser overrides")
check(LinkRouterConfig.load([defaults, nil]) == LinkRouterConfig.load([defaults]), "config: no user file")
check(LinkRouterConfig.load([defaults, json("{not json")]) == LinkRouterConfig.load([defaults]),
      "config: a malformed user file is skipped")
check(LinkRouterConfig.load([defaults, json(#"{"link_router": {"browser_bundle_id": ""}}"#)]).browserBundleID
    == "com.microsoft.edgemac", "config: an empty browser id keeps the default")
// Contract check: real repo config.default.json matches Swift's hardcoded defaults.
let repoDefault = try? Data(contentsOf: URL(fileURLWithPath: "config.default.json"))
check(repoDefault != nil && LinkRouterConfig.load([repoDefault]) == LinkRouterConfig(),
      "config: repo config.default.json matches hardcoded defaults")

// Route
check(Route(enabled: false, browserRunning: true, windowOnScreen: false) == .launchServices,
      "route: disabled hands links to LaunchServices")
check(Route(enabled: true, browserRunning: false, windowOnScreen: false) == .launchServices,
      "route: a cold start goes through LaunchServices")
check(Route(enabled: true, browserRunning: true, windowOnScreen: false) == .newWindow,
      "route: running, nothing on this Space: new window")
check(Route(enabled: true, browserRunning: true, windowOnScreen: true) == .tab,
      "route: running, a window on this Space: tab")

// Window detection
var nextID: UInt32 = 1
func window(pid: pid_t, layer: Int = 0, alpha: Double = 1, _ w: CGFloat, _ h: CGFloat) -> [String: Any] {
    nextID += 1
    return [
        kCGWindowNumber as String: NSNumber(value: nextID),
        kCGWindowOwnerPID as String: NSNumber(value: pid),
        kCGWindowLayer as String: NSNumber(value: layer),
        kCGWindowAlpha as String: NSNumber(value: alpha),
        kCGWindowBounds as String: CGRect(x: 0, y: 0, width: w, height: h).dictionaryRepresentation,
    ]
}
func id(_ w: [String: Any]) -> CGWindowID? { (w[kCGWindowNumber as String] as? NSNumber)?.uint32Value }
let edge: Set<pid_t> = [100, 101]
let main = window(pid: 100, 512, 768)
check(frontBrowserWindow([main], pids: edge) == id(main), "windows: a browser window")
check(frontBrowserWindow([window(pid: 200, 512, 768)], pids: edge) == nil, "windows: another app's window")
check(frontBrowserWindow([window(pid: 100, 320, 152)], pids: edge) == nil, "windows: a 320x152 bubble")
check(frontBrowserWindow([window(pid: 100, layer: 3, 512, 768)], pids: edge) == nil, "windows: a non-normal layer")
check(frontBrowserWindow([window(pid: 100, alpha: 0, 512, 768)], pids: edge) == nil, "windows: a transparent window")
check(frontBrowserWindow([], pids: edge) == nil, "windows: none on screen")
let back = window(pid: 101, 350, 250)
check(frontBrowserWindow([window(pid: 200, 900, 900), window(pid: 101, 320, 152), main, back], pids: edge) == id(main),
      "windows: the frontmost browser window, past another app's and a bubble")

// yabai's socket
check(yabaiMessage(["window", "--focus", "42"])
    == Data([19, 0, 0, 0] + Array("window".utf8) + [0] + Array("--focus".utf8) + [0] + Array("42".utf8) + [0, 0]),
      "yabai: length, NUL-terminated arguments, closing NUL")

// Arguments
let web = URL(string: "https://example.com/a?b=c")!
check(browserArguments([web], newWindow: true) == ["--new-window", "https://example.com/a?b=c"], "args: new window")
check(browserArguments([web], newWindow: false) == ["https://example.com/a?b=c"], "args: tab")
check(browserArguments([URL(fileURLWithPath: "/tmp/a.html")], newWindow: false) == ["file:///tmp/a.html"],
      "args: a file")
check(browserArguments([URL(string: "javascript:alert(1)")!, web], newWindow: false) == ["https://example.com/a?b=c"],
      "args: other schemes are dropped")
check(browserArguments([URL(string: "--utility-cmd-prefix=x")!], newWindow: true) == nil,
      "args: a switch-shaped link is dropped")
check(browserArguments([URL(string: "mailto:a@example.com")!], newWindow: true) == nil, "args: nothing left")

exit(failures == 0 ? 0 : 1)
