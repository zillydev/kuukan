// SpaceLink: a default-browser stand-in that opens each link on the active Space (docs/specs/2026-12-05-spacelink-design.md).
// LaunchServices starts it for a link; it routes the link to the configured Chromium browser and quits when idle.
import AppKit
import CoreGraphics
import Foundation
import os

/// `log show --predicate 'subsystem == "dev.zilly.kuukan.spacelink"'` lists each link's route.
private let log = Logger(subsystem: "dev.zilly.kuukan.spacelink", category: "route")

final class AppDelegate: NSObject, NSApplicationDelegate {
    private let queue = DispatchQueue(label: "dev.zilly.kuukan.spacelink.route")
    private var idleTimer: Timer?
    private var inFlight = 0

    func applicationDidFinishLaunching(_ notification: Notification) {
        scheduleExit()
    }

    func application(_ application: NSApplication, open urls: [URL]) {
        inFlight += 1
        idleTimer?.invalidate()
        queue.async {
            route(urls)
            DispatchQueue.main.async {
                self.inFlight -= 1
                if self.inFlight == 0 { self.scheduleExit() }
            }
        }
    }

    /// Nothing stays resident: the next link starts SpaceLink again in well under the time a browser takes.
    private func scheduleExit() {
        idleTimer?.invalidate()
        idleTimer = Timer.scheduledTimer(withTimeInterval: 1.5, repeats: false) { _ in NSApp.terminate(nil) }
    }
}

private func route(_ urls: [URL]) {
    let dir = FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent(".config/kuukan")
    let config = LinkRouterConfig.load(["config.default.json", "config.json"].map {
        try? Data(contentsOf: dir.appendingPathComponent($0))
    })
    guard let browser = NSWorkspace.shared.urlForApplication(withBundleIdentifier: config.browserBundleID) else {
        log.error("no app for link_router.browser_bundle_id \(config.browserBundleID, privacy: .public)")
        return
    }
    let pids = Set(NSRunningApplication.runningApplications(withBundleIdentifier: config.browserBundleID)
        .map(\.processIdentifier))
    var window: CGWindowID?
    if config.enabled && !pids.isEmpty {
        let windows = CGWindowListCopyWindowInfo([.optionOnScreenOnly, .excludeDesktopElements], kCGNullWindowID)
            as? [[String: Any]] ?? []
        window = frontBrowserWindow(windows, pids: pids)
    }
    var route = Route(enabled: config.enabled, browserRunning: !pids.isEmpty, windowOnScreen: window != nil)
    // Chromium hands a link to its most recently active window, whichever Space that is on, so this Space's window
    // is made the most recent first. yabai holds the Accessibility grant that takes, so SpaceLink needs none.
    if route == .tab, let window, !yabai(["window", "--focus", String(window)]) {
        route = .newWindow
    }
    log.notice("\(route.rawValue, privacy: .public) for \(urls.count) link(s)")
    if route == .launchServices || !runBrowser(browser, urls: urls, newWindow: route == .newWindow) {
        openWithLaunchServices(urls, browser: browser)
    }
}

/// Runs a yabai command over its socket, as `yabai -m ARGS` would; false when yabai is not running or refuses.
private func yabai(_ args: [String]) -> Bool {
    let path = "/tmp/yabai_\(NSUserName()).socket"
    let fd = socket(AF_UNIX, SOCK_STREAM, 0)
    guard fd >= 0 else { return false }
    defer { close(fd) }
    var addr = sockaddr_un()
    addr.sun_family = sa_family_t(AF_UNIX)
    withUnsafeMutableBytes(of: &addr.sun_path) { $0.copyBytes(from: Array(path.utf8.prefix($0.count - 1))) }
    let connected = withUnsafePointer(to: &addr) {
        $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { connect(fd, $0, socklen_t(MemoryLayout<sockaddr_un>.size)) }
    }
    guard connected == 0 else {
        log.error("yabai: no socket at \(path, privacy: .public)")
        return false
    }
    var timeout = timeval(tv_sec: 5, tv_usec: 0)
    for option in [SO_RCVTIMEO, SO_SNDTIMEO] {
        setsockopt(fd, SOL_SOCKET, option, &timeout, socklen_t(MemoryLayout<timeval>.size))
    }
    let message = yabaiMessage(args)
    let sent = message.withUnsafeBytes { send(fd, $0.baseAddress, message.count, 0) }
    guard sent == message.count else { return false }
    shutdown(fd, SHUT_WR)
    var reply = Data()
    var buffer = [UInt8](repeating: 0, count: 512)
    while true {
        let n = recv(fd, &buffer, buffer.count, 0)
        if n < 0 {
            log.error("yabai \(args.joined(separator: " "), privacy: .public): no answer")
            return false
        }
        if n == 0 { break }
        reply.append(buffer, count: n)
    }
    // yabai's failure replies start with BEL.
    if reply.first == 0x07 {
        log.error("yabai \(args.joined(separator: " "), privacy: .public): \(String(decoding: reply.dropFirst(), as: UTF8.self), privacy: .public)")
        return false
    }
    return true
}

/// Runs the browser's binary, which forwards the links to the running browser and exits. LaunchServices is not
/// used here: activating the app would bring forward its most recent window, on whichever Space that is.
private func runBrowser(_ browser: URL, urls: [URL], newWindow: Bool) -> Bool {
    guard let args = browserArguments(urls, newWindow: newWindow),
          let executable = Bundle(url: browser)?.executableURL
    else { return false }
    let process = Process()
    process.executableURL = executable
    process.arguments = args
    process.standardOutput = FileHandle.nullDevice
    process.standardError = FileHandle.nullDevice
    do {
        try process.run()
        process.waitUntilExit()
    } catch {
        log.error("running \(executable.path, privacy: .public) failed: \(error.localizedDescription, privacy: .public)")
        return false
    }
    if process.terminationStatus != 0 {
        log.error("\(executable.path, privacy: .public) exited \(process.terminationStatus)")
        return false
    }
    return true
}

private func openWithLaunchServices(_ urls: [URL], browser: URL) {
    let done = DispatchSemaphore(value: 0)
    NSWorkspace.shared.open(urls, withApplicationAt: browser, configuration: NSWorkspace.OpenConfiguration()) { _, error in
        if let error {
            log.error("opening with \(browser.path, privacy: .public) failed: \(error.localizedDescription, privacy: .public)")
        }
        done.signal()
    }
    _ = done.wait(timeout: .now() + 10)
}

let app = NSApplication.shared
let delegate = AppDelegate()
app.delegate = delegate
app.run()
