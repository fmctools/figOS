// figkeys: the Controller host's hands on macOS (link/examples/controller). It reads one command a line on stdin and
// answers one line ("ok …" or "err …"):
//   trusted [prompt]   Accessibility for this process (prompt: macOS asks the user, once)
//   locked             the screen is locked (yes / no)
//   front              the app in front: its bundle id and name
//   media KEY          a media key: playpause next previous volup voldown mute
//   keys SPEC          a keystroke to the app in front: cmd+shift+4, ctrl+alt+right, space, f5 …
// Keystrokes and media keys are posted with CGEvent, which macOS allows only to an app the user turned on in
// System Settings › Privacy & Security › Accessibility: the host asks once ("trusted prompt") and refuses until then.
import AppKit
import ApplicationServices
import Foundation

setvbuf(stdout, nil, _IOLBF, 0)

func reply(_ s: String) { print(s); fflush(stdout) }

let media: [String: Int32] = ["playpause": 16, "next": 17, "previous": 18, "volup": 0, "voldown": 1, "mute": 7]
func postMedia(_ key: Int32) {
    for down in [true, false] {
        let flags = NSEvent.ModifierFlags(rawValue: down ? 0xa00 : 0xb00)
        let data1 = Int((key << 16) | ((down ? 0xa : 0xb) << 8))
        let ev = NSEvent.otherEvent(with: .systemDefined, location: .zero, modifierFlags: flags, timestamp: 0,
                                    windowNumber: 0, context: nil, subtype: 8, data1: data1, data2: -1)
        ev?.cgEvent?.post(tap: .cghidEventTap)
    }
}

// US layout virtual key codes (Events.h)
let codes: [String: CGKeyCode] = [
    "a": 0, "s": 1, "d": 2, "f": 3, "h": 4, "g": 5, "z": 6, "x": 7, "c": 8, "v": 9, "b": 11, "q": 12, "w": 13, "e": 14, "r": 15,
    "y": 16, "t": 17, "1": 18, "2": 19, "3": 20, "4": 21, "6": 22, "5": 23, "=": 24, "9": 25, "7": 26, "-": 27, "8": 28, "0": 29,
    "]": 30, "o": 31, "u": 32, "[": 33, "i": 34, "p": 35, "return": 36, "l": 37, "j": 38, "'": 39, "k": 40, ";": 41, "\\": 42,
    ",": 43, "/": 44, "n": 45, "m": 46, ".": 47, "tab": 48, "space": 49, "`": 50, "delete": 51, "escape": 53, "esc": 53,
    "f1": 122, "f2": 120, "f3": 99, "f4": 118, "f5": 96, "f6": 97, "f7": 98, "f8": 100, "f9": 101, "f10": 109, "f11": 103,
    "f12": 111, "home": 115, "pageup": 116, "forwarddelete": 117, "end": 119, "pagedown": 121, "left": 123, "right": 124,
    "down": 125, "up": 126,
]
let mods: [String: CGEventFlags] = ["cmd": .maskCommand, "command": .maskCommand, "shift": .maskShift, "alt": .maskAlternate,
                                    "option": .maskAlternate, "opt": .maskAlternate, "ctrl": .maskControl, "control": .maskControl,
                                    "fn": .maskSecondaryFn]
func postKeys(_ spec: String) -> String? {
    var flags: CGEventFlags = []
    var key: CGKeyCode?
    for part in spec.lowercased().split(separator: "+").map(String.init) {
        if let m = mods[part] { flags.insert(m) } else if let k = codes[part] { key = k } else { return "unknown key \(part)" }
    }
    guard let k = key else { return "no key in \(spec)" }
    for down in [true, false] {
        guard let ev = CGEvent(keyboardEventSource: nil, virtualKey: k, keyDown: down) else { return "can't make the event" }
        ev.flags = flags
        ev.post(tap: .cghidEventTap)
    }
    return nil
}

func locked() -> Bool {
    guard let d = CGSessionCopyCurrentDictionary() as? [String: Any] else { return false }
    return (d["CGSSessionScreenIsLocked"] as? Bool) ?? false
}

// the built-in display's brightness: macOS has no public call for it, so DisplayServices is looked up at run time; no
// such framework or display: the host doesn't offer the level
typealias BrightnessGet = @convention(c) (UInt32, UnsafeMutablePointer<Float>) -> Int32
typealias BrightnessSet = @convention(c) (UInt32, Float) -> Int32
let displayServices = dlopen("/System/Library/PrivateFrameworks/DisplayServices.framework/DisplayServices", RTLD_LAZY)
let brightnessGet = dlsym(displayServices, "DisplayServicesGetBrightness").map { unsafeBitCast($0, to: BrightnessGet.self) }
let brightnessSet = dlsym(displayServices, "DisplayServicesSetBrightness").map { unsafeBitCast($0, to: BrightnessSet.self) }

// the app whose window is frontmost on screen (no run loop needed; window owners need no permission)
func front() -> (String, String) {
    let list = CGWindowListCopyWindowInfo([.optionOnScreenOnly, .excludeDesktopElements], kCGNullWindowID) as? [[String: Any]] ?? []
    for w in list where (w[kCGWindowLayer as String] as? Int) == 0 {
        if let pid = w[kCGWindowOwnerPID as String] as? pid_t, let app = NSRunningApplication(processIdentifier: pid) {
            return (app.bundleIdentifier ?? "", app.localizedName ?? "")
        }
    }
    return ("", "")
}

while let line = readLine() {
    let words = line.split(separator: " ", maxSplits: 1).map(String.init)
    guard let cmd = words.first else { continue }
    let arg = words.count > 1 ? words[1] : ""
    switch cmd {
    case "trusted":
        let opts = [kAXTrustedCheckOptionPrompt.takeUnretainedValue() as String: arg == "prompt"] as CFDictionary
        reply(AXIsProcessTrustedWithOptions(opts) ? "ok yes" : "ok no")
    case "brightness":                                   // brightness: the built-in display's, 0…1; brightness V: set it
        guard let get = brightnessGet, let set = brightnessSet else { reply("err no built-in display brightness here"); break }
        let display = CGMainDisplayID()
        if let v = Float(arg) { reply(set(display, v) == 0 ? "ok" : "err brightness not set") }
        else { var b: Float = 0; reply(get(display, &b) == 0 ? "ok \(b)" : "err no built-in display brightness here") }
    case "locked": reply(locked() ? "ok yes" : "ok no")
    case "front": let (id, name) = front(); reply("ok \(id) \(name)")
    case "media":
        guard let k = media[arg] else { reply("err unknown media key \(arg)"); continue }
        if !AXIsProcessTrusted() { reply("err no Accessibility permission"); continue }
        postMedia(k); reply("ok")
    case "keys":
        if !AXIsProcessTrusted() { reply("err no Accessibility permission"); continue }
        if let e = postKeys(arg) { reply("err \(e)") } else { reply("ok") }
    default: reply("err unknown command \(cmd)")
    }
}
