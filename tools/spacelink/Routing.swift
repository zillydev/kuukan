import CoreGraphics
import Foundation

/// `link_router` from config.default.json overlaid with ~/.config/kuukan/config.json.
struct LinkRouterConfig: Equatable {
    var enabled = false
    var browserBundleID = "com.microsoft.edgemac"

    /// Each document's `link_router` keys override the earlier ones'; a missing or malformed document is skipped.
    static func load(_ documents: [Data?]) -> LinkRouterConfig {
        var config = LinkRouterConfig()
        for case let data? in documents {
            guard let root = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
                  let section = root["link_router"] as? [String: Any]
            else { continue }
            if let enabled = section["enabled"] as? Bool { config.enabled = enabled }
            if let id = section["browser_bundle_id"] as? String, !id.isEmpty { config.browserBundleID = id }
        }
        return config
    }
}

enum Route: String, Equatable {
    /// LaunchServices opens the links as it would without SpaceLink: disabled, or a cold start of the browser,
    /// which then opens its first window on the active Space.
    case launchServices = "launch services"
    /// The browser is running with no window on the active Space: a new window here.
    case newWindow = "new window"
    /// A browser window is on the active Space: a tab in it.
    case tab

    init(enabled: Bool, browserRunning: Bool, windowOnScreen: Bool) {
        if !enabled || !browserRunning {
            self = .launchServices
        } else {
            self = windowOnScreen ? .tab : .newWindow
        }
    }
}

/// The frontmost browser window of these processes among CGWindowList's on-screen windows (listed front to back).
/// Windows on another Space, minimized or hidden are not on screen; the size floor drops Chromium's small layer-0
/// bubbles (320x152 seen).
func frontBrowserWindow(_ windows: [[String: Any]], pids: Set<pid_t>) -> CGWindowID? {
    for info in windows {
        guard let pid = (info[kCGWindowOwnerPID as String] as? NSNumber)?.int32Value, pids.contains(pid),
              (info[kCGWindowLayer as String] as? NSNumber)?.intValue == 0,
              let alpha = (info[kCGWindowAlpha as String] as? NSNumber)?.doubleValue, alpha > 0,
              let bounds = info[kCGWindowBounds as String] as? NSDictionary,
              let rect = CGRect(dictionaryRepresentation: bounds),
              rect.width >= 350, rect.height >= 250,
              let id = (info[kCGWindowNumber as String] as? NSNumber)?.uint32Value
        else { continue }
        return id
    }
    return nil
}

/// A message on yabai's socket: an Int32 length (native order), then each argument NUL-terminated, then a NUL.
func yabaiMessage(_ args: [String]) -> Data {
    var payload = Data()
    for arg in args {
        payload.append(contentsOf: Array(arg.utf8))
        payload.append(0)
    }
    payload.append(0)
    var length = Int32(payload.count)
    return Data(bytes: &length, count: 4) + payload
}

/// Arguments for the browser's own binary, which hands them to the running browser over Chromium's singleton
/// socket instead of going through LaunchServices. Only web and file URLs pass, so a link never becomes a switch.
/// Nil when no URL passes.
func browserArguments(_ urls: [URL], newWindow: Bool) -> [String]? {
    let links = urls.compactMap { url -> String? in
        let link = url.absoluteString
        guard let scheme = url.scheme?.lowercased(), ["http", "https", "file"].contains(scheme),
              !link.hasPrefix("-")
        else { return nil }
        return link
    }
    guard !links.isEmpty else { return nil }
    return (newWindow ? ["--new-window"] : []) + links
}
