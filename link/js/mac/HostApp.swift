// A figOS Link host as a Mac app (link/README.md, "A Mac app in one command"; built by mac/make-app.ts): a menu-bar
// item that runs the host (node and its script, bundled in Resources/host) and keeps it running. What it does:
//
//   - the host runs as this app: macOS asks for Automation, Accessibility and the local network in this app's name, and
//     the user turns them off here (System Settings lists the app), not under Terminal;
//   - no App Nap: an activity held for as long as it runs (idle sleep still allowed), the host at user-initiated QoS;
//   - the host is started again when it exits (after 1 s, then up to 30 s apart), and stopped when the app quits;
//   - the menu says what the host says (lines "@figlink {json}" on its stdout, link/js/src/app.ts): each paired device,
//     connected or not, a switch per device if the host has one, Pair a Device… (the code to compare comes up here),
//     Forget, Start at Login (off until the user turns it on: SMAppService), the System Settings pane it needs, the log
//     (~/Library/Logs/figOS/<App>.log), Quit.
//
//   HostApp                         the app (Resources/app.json says what to run)
//   HostApp --icon OUT.png SYMBOL   draws the app's icon (an SF Symbol on a rounded square) for the build
import AppKit
import Darwin
import ServiceManagement

struct AppConfig: Decodable {
    let name: String            // "Notes Host"
    let node: [String]          // node's paths, the first that exists is used
    let entry: String           // the host script, relative to Resources/host
    let args: [String]?
    let settings: String?       // "automation" | "accessibility" | "localNetwork": the pane it needs
    let settingsName: String?   // "Automation"
    let symbol: String?         // the menu bar's SF Symbol
}

struct Device: Decodable { let id: String; let name: String; let connected: Bool; let on: Bool? }
struct Status: Decodable { let t: String; let pairing: Bool?; let devices: [Device]?; let `switch`: String?; let code: String?; let device: String?; let why: String?; let fingerprint: String? }

// MARK: - the icon (build time)

if CommandLine.arguments.count == 4 && CommandLine.arguments[1] == "--icon" {
    let size = 1024.0
    let img = NSImage(size: NSSize(width: size, height: size), flipped: false) { r in
        let bg = NSBezierPath(roundedRect: r.insetBy(dx: 100, dy: 100), xRadius: 185, yRadius: 185)
        NSGradient(starting: NSColor(calibratedRed: 0.20, green: 0.22, blue: 0.27, alpha: 1), ending: NSColor(calibratedRed: 0.08, green: 0.09, blue: 0.11, alpha: 1))!.draw(in: bg, angle: -90)
        let conf = NSImage.SymbolConfiguration(pointSize: 420, weight: .medium).applying(.init(paletteColors: [.white]))
        if let sym = NSImage(systemSymbolName: CommandLine.arguments[3], accessibilityDescription: nil)?.withSymbolConfiguration(conf) {
            let s = sym.size
            sym.draw(in: NSRect(x: (size - s.width) / 2, y: (size - s.height) / 2, width: s.width, height: s.height))
        }
        return true
    }
    guard let tiff = img.tiffRepresentation, let rep = NSBitmapImageRep(data: tiff), let png = rep.representation(using: .png, properties: [:]) else { exit(1) }
    try? png.write(to: URL(fileURLWithPath: CommandLine.arguments[2]))
    exit(0)
}

// MARK: - the host process

final class HostProcess {
    let cfg: AppConfig
    let res: URL
    var pid: pid_t = 0
    var stdinFD: Int32 = -1
    private var out: FileHandle?           // its stdout (held: a FileHandle let go closes its pipe)
    var onStatus: (Status) -> Void = { _ in }
    var onState: (String) -> Void = { _ in }
    var lastLine = ""
    private var startedAt = Date()
    private var backoff = 1.0
    private var quitting = false
    private let log: FileHandle?
    private let logURL: URL

    init(cfg: AppConfig, resources: URL) {
        self.cfg = cfg; self.res = resources
        let dir = FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent("Library/Logs/figOS")
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        logURL = dir.appendingPathComponent("\(cfg.name).log")
        // a log over 5 MB starts again (the old one kept as .1)
        if let a = try? FileManager.default.attributesOfItem(atPath: logURL.path), (a[.size] as? Int ?? 0) > 5_000_000 {
            try? FileManager.default.removeItem(at: logURL.appendingPathExtension("1"))
            try? FileManager.default.moveItem(at: logURL, to: logURL.appendingPathExtension("1"))
        }
        if !FileManager.default.fileExists(atPath: logURL.path) { FileManager.default.createFile(atPath: logURL.path, contents: nil) }
        log = try? FileHandle(forWritingTo: logURL)
        _ = try? log?.seekToEnd()
    }
    var logPath: URL { logURL }

    private let logQ = DispatchQueue(label: "log")      // one writer: lines come from the pipe's queue and the main one
    func write(_ s: String) {
        let stamp = ISO8601DateFormatter().string(from: Date())
        logQ.async { [log] in log?.write("\(stamp) \(s)\n".data(using: .utf8)!) }
    }

    func node() -> String? { cfg.node.first { FileManager.default.isExecutableFile(atPath: $0) } }

    func start() {
        guard let node = node() else { onState("Node.js isn't installed (brew install node)"); write("no node at \(cfg.node)"); return }
        let script = res.appendingPathComponent("host").appendingPathComponent(cfg.entry).path
        var argv = [node, script] + (cfg.args ?? [])
        var env = ProcessInfo.processInfo.environment
        env["FIGOS_LINK_APP"] = "1"
        env["FIGOS_LINK_APP_NAME"] = cfg.name
        env["FIGOS_LINK_APP_LOGIN"] = SMAppService.mainApp.status == .enabled ? "1" : "0"
        env["PATH"] = "/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin" + (env["PATH"].map { ":" + $0 } ?? "")
        env["NODE_NO_WARNINGS"] = "1"
        var inP: [Int32] = [0, 0], outP: [Int32] = [0, 0]
        pipe(&inP); pipe(&outP)
        var fa: posix_spawn_file_actions_t?
        posix_spawn_file_actions_init(&fa)
        posix_spawn_file_actions_adddup2(&fa, inP[0], 0)
        posix_spawn_file_actions_adddup2(&fa, outP[1], 1)
        posix_spawn_file_actions_adddup2(&fa, outP[1], 2)
        for fd in [inP[0], inP[1], outP[0], outP[1]] { posix_spawn_file_actions_addclose(&fa, fd) }
        var attr: posix_spawnattr_t?
        posix_spawnattr_init(&attr)
        posix_spawnattr_set_qos_class_np(&attr, QOS_CLASS_USER_INITIATED)
        posix_spawnattr_setflags(&attr, Int16(POSIX_SPAWN_CLOEXEC_DEFAULT))   // only its three pipes go to the host
        // (no disclaim: started by launchd, as `open`, Finder and the login item do, this app is the responsible
        // process, and the host it starts asks macOS for permissions in this app's name)
        let cargs: [UnsafeMutablePointer<CChar>?] = argv.map { strdup($0) } + [nil]
        let cenv: [UnsafeMutablePointer<CChar>?] = env.map { strdup("\($0.key)=\($0.value)") } + [nil]
        var p: pid_t = 0
        let err = posix_spawn(&p, node, &fa, &attr, cargs, cenv)
        cargs.forEach { free($0) }; cenv.forEach { free($0) }
        posix_spawn_file_actions_destroy(&fa); posix_spawnattr_destroy(&attr)
        close(inP[0]); close(outP[1])
        argv.removeAll()
        if err != 0 { close(inP[1]); close(outP[0]); onState("Couldn't start the host: \(String(cString: strerror(err)))"); retry(); return }
        pid = p; stdinFD = inP[1]; startedAt = Date()
        write("started \(node) \(script) (pid \(p))")
        onState("")
        let out = FileHandle(fileDescriptor: outP[0], closeOnDealloc: true)
        self.out = out
        var buf = Data()
        out.readabilityHandler = { [weak self] h in
            let d = h.availableData
            guard let self else { return }
            if d.isEmpty { h.readabilityHandler = nil; return }
            buf.append(d)
            while let nl = buf.firstIndex(of: 10) {
                let line = String(decoding: buf[buf.startIndex..<nl], as: UTF8.self)
                buf.removeSubrange(buf.startIndex...nl)
                if line.hasPrefix("@figlink "), let st = try? JSONDecoder().decode(Status.self, from: Data(line.dropFirst(9).utf8)) {
                    DispatchQueue.main.async { self.onStatus(st) }
                } else if !line.isEmpty {
                    self.write(line)
                    DispatchQueue.main.async { self.lastLine = line }
                }
            }
        }
        DispatchQueue.global().async { [weak self] in
            var status: Int32 = 0
            while waitpid(p, &status, 0) < 0 && errno == EINTR {}
            DispatchQueue.main.async { self?.exited(status) }
        }
    }

    private func exited(_ status: Int32) {
        let sig = status & 0x7f, code = (status >> 8) & 0xff
        write("the host exited (\(sig != 0 ? "signal \(sig)" : "code \(code)"))")
        if stdinFD >= 0 { close(stdinFD); stdinFD = -1 }
        pid = 0
        if quitting { return }
        if Date().timeIntervalSince(startedAt) > 60 { backoff = 1 }
        let why = lastLine.isEmpty ? "It stopped" : lastLine
        onState("\(why). Starting it again in \(Int(backoff)) s")
        retry()
    }
    private func retry() {
        let wait = backoff
        backoff = min(backoff * 2, 30)
        DispatchQueue.main.asyncAfter(deadline: .now() + wait) { [weak self] in if let s = self, !s.quitting, s.pid == 0 { s.start() } }
    }

    func send(_ obj: [String: Any]) {
        guard stdinFD >= 0, let d = try? JSONSerialization.data(withJSONObject: obj) else { return }
        var line = d; line.append(10)
        line.withUnsafeBytes { _ = Darwin.write(stdinFD, $0.baseAddress, $0.count) }
    }

    /// Stops the host the way it likes: its stdin closed (it closes its sessions and DNS-SD and exits), then SIGTERM,
    /// then SIGKILL. restart: started again at once (Start at Login changed: the device's words follow).
    func stop(restart: Bool = false) {
        quitting = !restart
        guard pid > 0 else { return }
        let p = pid
        if stdinFD >= 0 { close(stdinFD); stdinFD = -1 }
        for _ in 0..<15 { if kill(p, 0) != 0 { return }; usleep(100_000) }
        kill(p, SIGTERM)
        for _ in 0..<20 { if kill(p, 0) != 0 { return }; usleep(100_000) }
        kill(p, SIGKILL)
    }
    func restart() { backoff = 0.2; stop(restart: true) }
}

// MARK: - the menu-bar item

final class App: NSObject, NSApplicationDelegate, NSMenuDelegate {
    var cfg: AppConfig!
    var host: HostProcess!
    var item: NSStatusItem!
    var status: Status?
    var state = "Starting…"
    var activity: NSObjectProtocol?
    var codeAlert: NSAlert?

    func applicationDidFinishLaunching(_ n: Notification) {
        let res = Bundle.main.resourceURL!
        guard let d = try? Data(contentsOf: res.appendingPathComponent("app.json")), let c = try? JSONDecoder().decode(AppConfig.self, from: d) else {
            let a = NSAlert(); a.messageText = "This app is missing its host (Resources/app.json)"; a.runModal(); NSApp.terminate(nil); return
        }
        cfg = c
        // one copy at a time: a second one quits (the first keeps the port)
        let me = NSRunningApplication.current
        if NSRunningApplication.runningApplications(withBundleIdentifier: Bundle.main.bundleIdentifier ?? "").contains(where: { $0 != me }) {
            NSApp.terminate(nil); return
        }
        // no App Nap while the host serves a device (idle system sleep is still allowed: the device copes with that)
        activity = ProcessInfo.processInfo.beginActivity(options: [.userInitiatedAllowingIdleSystemSleep, .latencyCritical], reason: "\(c.name) serves a figOS device")
        item = NSStatusBar.system.statusItem(withLength: NSStatusItem.squareLength)
        item.button?.image = NSImage(systemSymbolName: c.symbol ?? "laptopcomputer", accessibilityDescription: c.name)
        item.button?.image?.isTemplate = true
        item.button?.appearsDisabled = true
        let menu = NSMenu(); menu.delegate = self; menu.autoenablesItems = false
        item.menu = menu
        host = HostProcess(cfg: c, resources: res)
        host.onStatus = { [weak self] st in self?.got(st) }
        host.onState = { [weak self] s in self?.state = s; self?.refresh() }
        host.start()
        refresh()
    }

    func applicationWillTerminate(_ n: Notification) {
        host?.stop()
        if let a = activity { ProcessInfo.processInfo.endActivity(a) }
    }

    func got(_ st: Status) {
        switch st.t {
        case "status": status = st; state = ""
        case "code": askCode(st)
        case "paired":
            codeAlert?.window.close()
            note("Paired with \(st.device ?? "the device")", "Switch the apps on for it on the device if you haven't (Settings › Connected devices).")
        case "pairEnded":
            if let w = codeAlert?.window { NSApp.stopModal(); w.close() }
            note("Not paired", st.why ?? "")
        default: break
        }
        refresh()
    }

    func refresh() {
        let connected = status?.devices?.contains { $0.connected } ?? false
        item.button?.appearsDisabled = !connected
        item.button?.toolTip = "\(cfg.name): \(summary())"
    }

    func summary() -> String {
        if !state.isEmpty { return state }
        guard let ds = status?.devices else { return "Starting…" }
        if status?.pairing == true { return "Pairing: open Settings › Connected devices › Pair new device on the device" }
        if ds.isEmpty { return "No device paired yet" }
        let on = ds.filter { $0.connected }.map { $0.name }
        return on.isEmpty ? "Waiting for \(ds.map { $0.name }.joined(separator: ", "))" : "Connected to \(on.joined(separator: ", "))"
    }

    // the menu, built when it opens (always what the host said last)
    func menuNeedsUpdate(_ menu: NSMenu) {
        menu.removeAllItems()
        let head = NSMenuItem(title: cfg.name, action: nil, keyEquivalent: ""); head.isEnabled = false
        menu.addItem(head)
        let sum = NSMenuItem(title: summary(), action: nil, keyEquivalent: ""); sum.isEnabled = false
        menu.addItem(sum)
        menu.addItem(.separator())
        for d in status?.devices ?? [] {
            let it = NSMenuItem(title: "\(d.name): \(d.connected ? "connected" : "not connected")", action: nil, keyEquivalent: "")
            it.image = NSImage(systemSymbolName: d.connected ? "circle.fill" : "circle", accessibilityDescription: nil)
            let sub = NSMenu(); sub.autoenablesItems = false
            if let label = status?.switch {
                let s = NSMenuItem(title: label, action: #selector(toggle(_:)), keyEquivalent: ""); s.target = self
                s.state = d.on == true ? .on : .off; s.representedObject = d.id
                sub.addItem(s)
                sub.addItem(.separator())
            }
            let f = NSMenuItem(title: "Forget This Device…", action: #selector(forget(_:)), keyEquivalent: ""); f.target = self
            f.representedObject = d.id; f.toolTip = d.name
            sub.addItem(f)
            it.submenu = sub
            menu.addItem(it)
        }
        let pair = NSMenuItem(title: status?.pairing == true ? "Pairing…" : "Pair a Device…", action: #selector(pair), keyEquivalent: "")
        pair.target = self; pair.isEnabled = status != nil && status?.pairing != true
        menu.addItem(pair)
        menu.addItem(.separator())
        let login = NSMenuItem(title: "Start at Login", action: #selector(toggleLogin), keyEquivalent: ""); login.target = self
        login.state = SMAppService.mainApp.status == .enabled ? .on : .off
        menu.addItem(login)
        if let pane = cfg.settings {
            let s = NSMenuItem(title: "Open \(cfg.settingsName ?? pane) Settings…", action: #selector(openSettings), keyEquivalent: ""); s.target = self
            s.toolTip = "System Settings › Privacy & Security › \(cfg.settingsName ?? pane): switch on \(cfg.name)"
            menu.addItem(s)
        }
        let lg = NSMenuItem(title: "Show Log", action: #selector(showLog), keyEquivalent: ""); lg.target = self
        menu.addItem(lg)
        menu.addItem(.separator())
        let q = NSMenuItem(title: "Quit \(cfg.name)", action: #selector(quit), keyEquivalent: "q"); q.target = self
        menu.addItem(q)
    }

    @objc func pair() {
        NSApp.activate(ignoringOtherApps: true)
        let a = NSAlert()
        a.messageText = "Pair a device with \(cfg.name)"
        a.informativeText = "On the device, open Settings › Connected devices › Pair new device. When it says it's waiting, click Continue: the code to compare comes up here."
        a.addButton(withTitle: "Continue"); a.addButton(withTitle: "Cancel")
        if a.runModal() == .alertFirstButtonReturn { host.send(["cmd": "pair"]) }
    }
    func askCode(_ st: Status) {
        NSApp.activate(ignoringOtherApps: true)
        let a = NSAlert()
        a.messageText = "Pair with \(st.device ?? "this device")?"
        a.informativeText = "Check that the device shows this code:\n\n\(st.code ?? "")\n\nThen allow it on the device too."
        a.addButton(withTitle: "Same Code: Pair")
        a.addButton(withTitle: "Cancel")
        codeAlert = a
        let ok = a.runModal() == .alertFirstButtonReturn
        codeAlert = nil
        host.send(["cmd": "code", "ok": ok])
    }
    @objc func forget(_ m: NSMenuItem) {
        guard let id = m.representedObject as? String else { return }
        NSApp.activate(ignoringOtherApps: true)
        let a = NSAlert()
        a.messageText = "Forget \(m.toolTip ?? "this device")?"
        a.informativeText = "It won't be able to reach \(cfg.name) until you pair it again. Do this for a device you lost."
        a.addButton(withTitle: "Forget"); a.addButton(withTitle: "Cancel")
        if a.runModal() == .alertFirstButtonReturn { host.send(["cmd": "forget", "id": id]) }
    }
    @objc func toggle(_ m: NSMenuItem) {
        guard let id = m.representedObject as? String else { return }
        host.send(["cmd": "switch", "id": id, "on": m.state != .on])
    }
    @objc func toggleLogin() {
        defer { host.restart() }             // the host tells the device whether it starts at login: started again
        do {
            if SMAppService.mainApp.status == .enabled { try SMAppService.mainApp.unregister() }
            else {
                try SMAppService.mainApp.register()
                if SMAppService.mainApp.status == .requiresApproval { SMAppService.openSystemSettingsLoginItems() }
            }
        } catch {
            note("Start at Login didn't change", "\(error.localizedDescription) Add \(cfg.name) in System Settings › General › Login Items.")
            SMAppService.openSystemSettingsLoginItems()
        }
    }
    @objc func openSettings() {
        let panes = ["automation": "Privacy_Automation", "accessibility": "Privacy_Accessibility", "localNetwork": "Privacy_LocalNetwork"]
        if let p = panes[cfg.settings ?? ""], let u = URL(string: "x-apple.systempreferences:com.apple.preference.security?\(p)") { NSWorkspace.shared.open(u) }
    }
    @objc func showLog() { NSWorkspace.shared.open(host.logPath) }
    @objc func quit() { NSApp.terminate(nil) }

    func note(_ title: String, _ text: String) {
        NSApp.activate(ignoringOtherApps: true)
        let a = NSAlert(); a.messageText = title; a.informativeText = text; a.addButton(withTitle: "OK")
        a.runModal()
    }
}

let app = NSApplication.shared
let delegate = App()
app.delegate = delegate
app.setActivationPolicy(.accessory)
signal(SIGPIPE, SIG_IGN)
// SIGTERM (a logout, `kill`): quit the way the menu's Quit does, the host stopped first
signal(SIGTERM, SIG_IGN)
let term = DispatchSource.makeSignalSource(signal: SIGTERM, queue: .main)
term.setEventHandler { NSApp.terminate(nil) }
term.resume()
app.run()
