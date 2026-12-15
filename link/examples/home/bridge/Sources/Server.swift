// The bridge's API: HTTP/1.1 on 127.0.0.1 only (port 47231), JSON, every request but /claim with
// "Authorization: Bearer <token>". The token is made by the Home host (~/.figos/home/token, 0600) and handed over
// once with POST /claim while the bridge has none; the bridge keeps only its SHA-256. No request is logged with its
// headers, so the token never is. A request with an Origin header (a web page) or another Host is refused.
import CryptoKit
import Foundation
import Network

final class Server {
    static let shared = Server()
    static let defaultPort: UInt16 = 47231
    private(set) var port: UInt16 = 0

    private var listener: NWListener?
    private let q = DispatchQueue(label: "dev.figos.home.server")
    private var streams: [ObjectIdentifier: NWConnection] = [:]   // /events, on q
    private var beat: DispatchSourceTimer?

    private let tokenKey = "tokenSHA256"
    private var tokenHash: Data? {
        get { UserDefaults.standard.data(forKey: tokenKey) }
        set { UserDefaults.standard.set(newValue, forKey: tokenKey) }
    }

    func start() {
        HomeModel.shared.onEvent = { [weak self] e in self?.broadcast(e) }
        let params = NWParameters.tcp
        params.requiredLocalEndpoint = .hostPort(host: "127.0.0.1", port: NWEndpoint.Port(rawValue: Server.defaultPort)!)
        params.allowLocalEndpointReuse = true
        do {
            let l = try NWListener(using: params)
            l.newConnectionHandler = { [weak self] c in self?.accept(c) }
            l.stateUpdateHandler = { [weak self] st in
                DispatchQueue.main.async {
                    if case .ready = st { self?.port = Server.defaultPort }
                    if case .failed = st { self?.port = 0; HomeModel.shared.status = "Can't listen on 127.0.0.1:\(Server.defaultPort): is figOS Home open twice?" }
                    HomeModel.shared.refreshStatus()
                }
            }
            l.start(queue: q)
            listener = l
        } catch {
            HomeModel.shared.status = "Can't listen: \(error.localizedDescription)"
        }
        let t = DispatchSource.makeTimerSource(queue: q)
        t.schedule(deadline: .now() + 15, repeating: 15)
        t.setEventHandler { [weak self] in self?.sendAll(Data(": beat\n\n".utf8)) }
        t.resume()
        beat = t
    }

    // ----- connections -----

    private func accept(_ c: NWConnection) {
        c.start(queue: q)
        read(c, Data())
        q.asyncAfter(deadline: .now() + 10) { [weak self] in   // a request that never completes
            guard let self, self.streams[ObjectIdentifier(c)] == nil, c.state == .ready || c.state == .preparing else { return }
            if !self.answered.contains(ObjectIdentifier(c)) { c.cancel() }
        }
    }
    private var answered = Set<ObjectIdentifier>()

    private func read(_ c: NWConnection, _ buf: Data) {
        c.receive(minimumIncompleteLength: 1, maximumLength: 65536) { [weak self] data, _, done, err in
            guard let self else { return }
            var b = buf
            if let data { b.append(data) }
            if err != nil { c.cancel(); return }
            if b.count > 80_000 { self.reply(c, 413, ["error": "too big"]); return }
            if let req = Request.parse(b) { self.handle(c, req); return }
            if done { c.cancel(); return }
            self.read(c, b)
        }
    }

    private func reply(_ c: NWConnection, _ status: Int, _ body: Any) {
        answered.insert(ObjectIdentifier(c))
        let data = (try? JSONSerialization.data(withJSONObject: body, options: [.fragmentsAllowed])) ?? Data("{}".utf8)
        var head = "HTTP/1.1 \(status) \(status < 300 ? "OK" : "Error")\r\nContent-Type: application/json\r\n"
        head += "Content-Length: \(data.count)\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n"
        c.send(content: Data(head.utf8) + data, completion: .contentProcessed { _ in c.cancel() })
        q.asyncAfter(deadline: .now() + 1) { [weak self] in self?.answered.remove(ObjectIdentifier(c)) }
    }

    private func answer(_ c: NWConnection, _ r: Result<[String: Any], APIError>) {
        q.async {
            switch r {
            case .success(let o): self.reply(c, 200, o)
            case .failure(let e): self.reply(c, e.status, ["error": e.message])
            }
        }
    }

    // ----- the API -----

    private func handle(_ c: NWConnection, _ r: Request) {
        if r.headers["origin"] != nil { reply(c, 403, ["error": "no browsers"]); return }
        let host = r.headers["host"] ?? ""
        if host != "127.0.0.1:\(Server.defaultPort)" && host != "localhost:\(Server.defaultPort)" { reply(c, 403, ["error": "wrong host"]); return }

        if r.method == "POST" && r.path == "/claim" {
            guard let t = r.json["token"] as? String, t.count >= 32 else { reply(c, 400, ["error": "a token of 32 characters or more"]); return }
            DispatchQueue.main.async {
                let h = Data(SHA256.hash(data: Data(t.utf8)))
                if let have = self.tokenHash {
                    // already claimed: the same token again is fine, another is refused
                    self.answer(c, have == h ? .success(["claimed": true]) : .failure(APIError(status: 409, message: "figOS Home already has a host's token")))
                    return
                }
                self.tokenHash = h
                NSLog("figOS Home: a host claimed the bridge")
                self.answer(c, .success(["claimed": true]))
            }
            return
        }
        guard authorized(r) else { reply(c, 401, ["error": tokenHash == nil ? "unclaimed: POST /claim first" : "bad token"]); return }

        let home = r.query["home"]
        DispatchQueue.main.async {
            let m = HomeModel.shared
            switch (r.method, r.path) {
            case ("GET", "/status"): self.answer(c, .success(m.statusJSON()))
            case ("GET", "/homes"): self.answer(c, Result { try m.homes() }.mapError { $0 as? APIError ?? APIError(status: 500, message: "\($0)") })
            case ("GET", "/rooms"): self.answer(c, Result { try m.rooms(home: home) }.mapError { $0 as? APIError ?? APIError(status: 500, message: "\($0)") })
            case ("GET", "/accessories"):
                m.accessories(home: home, room: r.query["room"], read: r.query["read"] == "1") { self.answer(c, $0) }
            case ("GET", "/scenes"): self.answer(c, Result { try m.scenes(home: home) }.mapError { $0 as? APIError ?? APIError(status: 500, message: "\($0)") })
            case ("POST", "/scenes/run"): m.runScene(r.json) { self.answer(c, $0) }
            case ("GET", "/characteristic"):
                guard let id = r.query["id"] else { self.answer(c, .failure(APIError(status: 400, message: "id"))); return }
                m.readCharacteristic(id) { self.answer(c, $0) }
            case ("POST", "/characteristic"): m.writeCharacteristic(r.json) { self.answer(c, $0) }
            case ("GET", "/events"): self.q.async { self.openStream(c) }
            default: self.answer(c, .failure(APIError(status: 404, message: "no \(r.method) \(r.path)")))
            }
        }
    }

    private func authorized(_ r: Request) -> Bool {
        guard let have = tokenHash, let a = r.headers["authorization"], a.hasPrefix("Bearer ") else { return false }
        let got = Data(SHA256.hash(data: Data(a.dropFirst(7).utf8)))
        guard got.count == have.count else { return false }
        var d: UInt8 = 0
        for (x, y) in zip(got, have) { d |= x ^ y }
        return d == 0
    }

    // ----- /events: server-sent events, one JSON object a change -----

    private func openStream(_ c: NWConnection) {
        answered.insert(ObjectIdentifier(c))
        streams[ObjectIdentifier(c)] = c
        let head = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-store\r\nConnection: keep-alive\r\n\r\n: figOS Home\n\n"
        c.send(content: Data(head.utf8), completion: .contentProcessed { _ in })
        c.stateUpdateHandler = { [weak self] st in
            switch st { case .failed, .cancelled: self?.q.async { self?.streams[ObjectIdentifier(c)] = nil }
            default: break }
        }
        c.receive(minimumIncompleteLength: 1, maximumLength: 1024) { [weak self] _, _, done, err in   // the client went away
            if done || err != nil { self?.q.async { self?.streams[ObjectIdentifier(c)] = nil; c.cancel() } }
        }
    }

    private func broadcast(_ e: [String: Any]) {
        guard let d = try? JSONSerialization.data(withJSONObject: e) else { return }
        q.async { self.sendAll(Data("data: ".utf8) + d + Data("\n\n".utf8)) }
    }

    private func sendAll(_ d: Data) {
        for (k, c) in streams {
            c.send(content: d, completion: .contentProcessed { [weak self] err in
                if err != nil { self?.q.async { self?.streams[k] = nil; c.cancel() } }
            })
        }
    }
}

struct Request {
    let method: String, path: String
    let query: [String: String], headers: [String: String]
    let json: [String: Any]

    /// a whole request in b, or nil while it's still coming
    static func parse(_ b: Data) -> Request? {
        guard let end = b.range(of: Data("\r\n\r\n".utf8)) else { return nil }
        guard let head = String(data: b[..<end.lowerBound], encoding: .utf8) else { return nil }
        var lines = head.components(separatedBy: "\r\n")
        let first = lines.removeFirst().split(separator: " ")
        guard first.count >= 2 else { return nil }
        var headers: [String: String] = [:]
        for l in lines {
            guard let i = l.firstIndex(of: ":") else { continue }
            headers[l[..<i].lowercased()] = l[l.index(after: i)...].trimmingCharacters(in: .whitespaces)
        }
        let len = Int(headers["content-length"] ?? "0") ?? 0
        let body = b[end.upperBound...]
        if body.count < len { return nil }
        let comps = URLComponents(string: String(first[1]))
        var query: [String: String] = [:]
        for item in comps?.queryItems ?? [] { query[item.name] = item.value ?? "" }
        let json = (len > 0 ? (try? JSONSerialization.jsonObject(with: body.prefix(len))) as? [String: Any] : nil) ?? [:]
        return Request(method: String(first[0]), path: comps?.path ?? "/", query: query, headers: headers, json: json)
    }
}
