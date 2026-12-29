// Prints "Dark" or "Light" from global defaults without importing AppKit, avoiding a WindowServer
// connection that leaks a Mach port per short-lived invocation on macOS 27.2.1.
import Foundation

let style = UserDefaults.standard.string(forKey: "AppleInterfaceStyle")
print(style == "Dark" ? "Dark" : "Light")
