// HomeKit, as the bridge's API sees it: homes, rooms, accessories with the services and characteristics a figOS device
// control needs (each characteristic under a short key), scenes, reads, writes and change events.
// Every HomeKit call runs on the main queue.
import Foundation
import HomeKit

/// The characteristics the API exposes, by HomeKit type → short key. Anything else is left out.
let charKeys: [String: String] = [
    HMCharacteristicTypePowerState: "on",
    HMCharacteristicTypeActive: "active",
    HMCharacteristicTypeBrightness: "bri",
    HMCharacteristicTypeHue: "hue",
    HMCharacteristicTypeSaturation: "sat",
    HMCharacteristicTypeColorTemperature: "ct",
    HMCharacteristicTypeCurrentTemperature: "temp",
    HMCharacteristicTypeTargetTemperature: "tgt",
    HMCharacteristicTypeCurrentHeatingCooling: "hc",
    HMCharacteristicTypeTargetHeatingCooling: "thc",
    HMCharacteristicTypeHeatingThreshold: "heat",
    HMCharacteristicTypeCoolingThreshold: "cool",
    HMCharacteristicTypeCurrentLockMechanismState: "lock",
    HMCharacteristicTypeTargetLockMechanismState: "tlock",
    HMCharacteristicTypeCurrentDoorState: "door",
    HMCharacteristicTypeTargetDoorState: "tdoor",
    HMCharacteristicTypeObstructionDetected: "obst",
    HMCharacteristicTypeCurrentPosition: "pos",
    HMCharacteristicTypeTargetPosition: "tpos",
    HMCharacteristicTypeRotationSpeed: "speed",
    HMCharacteristicTypeOutletInUse: "inuse",
    HMCharacteristicTypeCurrentRelativeHumidity: "hum",
    HMCharacteristicTypeMotionDetected: "motion",
    HMCharacteristicTypeContactState: "contact",
    HMCharacteristicTypeOccupancyDetected: "occ",
    HMCharacteristicTypeCurrentLightLevel: "lux",
    HMCharacteristicTypeAirQuality: "aq",
    HMCharacteristicTypeSmokeDetected: "smoke",
    HMCharacteristicTypeCarbonMonoxideDetected: "co",
    HMCharacteristicTypeCarbonDioxideDetected: "co2",
    HMCharacteristicTypeBatteryLevel: "batt",
    HMCharacteristicTypeStatusLowBattery: "lowbatt",
]

/// Service types → a kind. Services of other types are left out.
let serviceKinds: [String: String] = [
    HMServiceTypeLightbulb: "light",
    HMServiceTypeSwitch: "switch",
    HMServiceTypeOutlet: "outlet",
    HMServiceTypeFan: "fan",
    HMServiceTypeAirPurifier: "purifier",
    HMServiceTypeThermostat: "thermostat",
    HMServiceTypeHeaterCooler: "heatercooler",
    HMServiceTypeLockMechanism: "lock",
    HMServiceTypeGarageDoorOpener: "garage",
    HMServiceTypeDoor: "door",
    HMServiceTypeWindow: "window",
    HMServiceTypeWindowCovering: "blind",
    HMServiceTypeTemperatureSensor: "temperature",
    HMServiceTypeHumiditySensor: "humidity",
    HMServiceTypeMotionSensor: "motion",
    HMServiceTypeContactSensor: "contact",
    HMServiceTypeOccupancySensor: "occupancy",
    HMServiceTypeLightSensor: "lightlevel",
    HMServiceTypeAirQualitySensor: "airquality",
    HMServiceTypeSmokeSensor: "smoke",
    HMServiceTypeLeakSensor: "leak",
    HMServiceTypeCarbonMonoxideSensor: "co",
    HMServiceTypeCarbonDioxideSensor: "co2",
]

/// Kinds whose writes open something or let someone in: a write needs "confirmed": true.
let secureKinds: Set<String> = ["lock", "garage", "door", "window"]

struct APIError: Error { let status: Int; let message: String }

final class HomeModel: NSObject, ObservableObject, HMHomeManagerDelegate, HMHomeDelegate, HMAccessoryDelegate {
    static let shared = HomeModel()
    @Published var status = "Starting…"

    private var manager: HMHomeManager?
    private(set) var loaded = false
    /// change events, to the server's /events streams
    var onEvent: (([String: Any]) -> Void)?

    func start() {
        let m = HMHomeManager()
        m.delegate = self
        manager = m
        updateStatus()
    }

    // ----- delegates -----

    func homeManagerDidUpdateHomes(_ manager: HMHomeManager) {
        loaded = true
        wire()
        updateStatus()
        onEvent?(["t": "structure"])
    }

    func homeManager(_ manager: HMHomeManager, didUpdate status: HMHomeManagerAuthorizationStatus) { updateStatus() }
    func homeManager(_ manager: HMHomeManager, didAdd home: HMHome) { structureChanged() }
    func homeManager(_ manager: HMHomeManager, didRemove home: HMHome) { structureChanged() }
    func homeManagerDidUpdatePrimaryHome(_ manager: HMHomeManager) { structureChanged() }
    func homeDidUpdateName(_ home: HMHome) { structureChanged() }
    func home(_ home: HMHome, didAdd accessory: HMAccessory) { structureChanged() }
    func home(_ home: HMHome, didRemove accessory: HMAccessory) { structureChanged() }
    func home(_ home: HMHome, didAdd room: HMRoom) { structureChanged() }
    func home(_ home: HMHome, didRemove room: HMRoom) { structureChanged() }
    func home(_ home: HMHome, didUpdateNameFor room: HMRoom) { structureChanged() }
    func home(_ home: HMHome, didUpdate room: HMRoom, for accessory: HMAccessory) { structureChanged() }
    func home(_ home: HMHome, didAdd actionSet: HMActionSet) { structureChanged() }
    func home(_ home: HMHome, didRemove actionSet: HMActionSet) { structureChanged() }
    func home(_ home: HMHome, didUpdateNameFor actionSet: HMActionSet) { structureChanged() }
    func accessoryDidUpdateName(_ accessory: HMAccessory) { structureChanged() }
    func accessoryDidUpdateServices(_ accessory: HMAccessory) { structureChanged() }

    func accessoryDidUpdateReachability(_ accessory: HMAccessory) {
        if accessory.isReachable { subscribe(accessory) }
        onEvent?(["t": "reach", "a": accessory.uniqueIdentifier.uuidString, "r": accessory.isReachable])
    }

    func accessory(_ accessory: HMAccessory, service: HMService, didUpdateValueFor c: HMCharacteristic) {
        guard let k = charKeys[c.characteristicType] else { return }
        onEvent?(["t": "value", "a": accessory.uniqueIdentifier.uuidString, "s": service.uniqueIdentifier.uuidString,
                  "c": c.uniqueIdentifier.uuidString, "k": k, "v": jsonValue(c.value)])
    }

    private func structureChanged() {
        wire()
        updateStatus()
        onEvent?(["t": "structure"])
    }

    /// delegates on every home and accessory, and notifications on what we expose
    private func wire() {
        for h in manager?.homes ?? [] {
            h.delegate = self
            for a in h.accessories { a.delegate = self; if a.isReachable { subscribe(a) } }
        }
    }

    private func subscribe(_ a: HMAccessory) {
        for s in a.services where serviceKinds[s.serviceType] != nil {
            for c in s.characteristics where charKeys[c.characteristicType] != nil
                && c.properties.contains(HMCharacteristicPropertySupportsEventNotification) && !c.isNotificationEnabled {
                c.enableNotification(true) { _ in }
            }
        }
    }

    var authorization: String {
        guard let m = manager else { return "unknown" }
        let s = m.authorizationStatus
        if s.contains(.authorized) { return "authorized" }
        if s.contains(.restricted) { return "restricted" }
        if s.contains(.determined) { return "denied" }
        return "undetermined"
    }

    private func updateStatus() {
        switch authorization {
        case "denied": status = "No access to Home data: turn on figOS Home in System Settings › Privacy & Security › Home."
        case "restricted": status = "Home data is restricted on this Mac."
        default:
            guard loaded, let m = manager else { status = "Loading Apple Home…"; return }
            let home = m.primaryHome ?? m.homes.first
            guard let home else { status = "No home in Apple Home"; return }
            let n = m.homes.reduce(0) { $0 + $1.accessories.count }
            status = "Serving \(n) accessor\(n == 1 ? "y" : "ies") in \(home.name)" + (m.homes.count > 1 ? " and \(m.homes.count - 1) more" : "")
                + (Server.shared.port > 0 ? "" : " (not listening)")
        }
    }

    func refreshStatus() { updateStatus() }

    // ----- lookups -----

    private func home(_ id: String?) throws -> HMHome {
        guard loaded, let m = manager else { throw APIError(status: 503, message: "Apple Home hasn't loaded yet") }
        if let id, !id.isEmpty {
            guard let h = m.homes.first(where: { $0.uniqueIdentifier.uuidString == id }) else { throw APIError(status: 404, message: "no such home") }
            return h
        }
        guard let h = m.primaryHome ?? m.homes.first else { throw APIError(status: 404, message: "no home in Apple Home") }
        return h
    }

    private func find(characteristic id: String) throws -> (HMHome, HMAccessory, HMService, HMCharacteristic) {
        guard loaded, let m = manager else { throw APIError(status: 503, message: "Apple Home hasn't loaded yet") }
        for h in m.homes { for a in h.accessories { for s in a.services { for c in s.characteristics where c.uniqueIdentifier.uuidString == id {
            return (h, a, s, c)
        } } } }
        throw APIError(status: 404, message: "no such characteristic")
    }

    // ----- the API's answers -----

    func statusJSON() -> [String: Any] {
        let homes = manager?.homes ?? []
        return ["ready": loaded, "authorization": authorization, "homes": homes.count,
                "accessories": homes.reduce(0) { $0 + $1.accessories.count }, "status": status]
    }

    func homes() throws -> [String: Any] {
        guard loaded, let m = manager else { throw APIError(status: 503, message: "Apple Home hasn't loaded yet") }
        let primary = (m.primaryHome ?? m.homes.first)?.uniqueIdentifier
        return ["homes": m.homes.map { ["id": $0.uniqueIdentifier.uuidString, "name": $0.name, "primary": $0.uniqueIdentifier == primary] }]
    }

    func rooms(home id: String?) throws -> [String: Any] {
        let h = try home(id)
        var rooms = h.rooms.map { r -> [String: Any] in
            ["id": r.uniqueIdentifier.uuidString, "name": r.name, "accessories": r.accessories.count]
        }
        let def = h.roomForEntireHome()
        let loose = h.accessories.filter { $0.room == nil || $0.room?.uniqueIdentifier == def.uniqueIdentifier }.count
        if loose > 0 { rooms.append(["id": def.uniqueIdentifier.uuidString, "name": def.name, "accessories": loose, "default": true]) }
        return ["home": h.uniqueIdentifier.uuidString, "rooms": rooms]
    }

    /// accessories (of a room, or all), each with the services and characteristics we expose; `read` asks every
    /// readable one for a fresh value first (at most 2 s), else the values are HomeKit's cached ones
    func accessories(home id: String?, room: String?, read: Bool, done: @escaping (Result<[String: Any], APIError>) -> Void) {
        let h: HMHome
        do { h = try home(id) } catch let e as APIError { done(.failure(e)); return } catch { return }
        let def = h.roomForEntireHome().uniqueIdentifier
        var list = h.accessories
        if let room, !room.isEmpty {
            list = list.filter { ($0.room?.uniqueIdentifier ?? def).uuidString == room }
        }
        let build = { [weak self] in
            guard let self else { return }
            done(.success(["home": h.uniqueIdentifier.uuidString, "accessories": list.map { self.accessoryJSON($0, def: def) }]))
        }
        guard read else { build(); return }
        let g = DispatchGroup()
        for a in list where a.isReachable {
            for s in a.services where serviceKinds[s.serviceType] != nil {
                for c in s.characteristics where charKeys[c.characteristicType] != nil && c.properties.contains(HMCharacteristicPropertyReadable) {
                    g.enter()
                    c.readValue { _ in g.leave() }
                }
            }
        }
        var finished = false
        let finish = { if !finished { finished = true; build() } }
        g.notify(queue: .main, execute: finish)
        DispatchQueue.main.asyncAfter(deadline: .now() + 2, execute: finish)
    }

    private func accessoryJSON(_ a: HMAccessory, def: UUID) -> [String: Any] {
        var services: [[String: Any]] = []
        for s in a.services {
            guard let kind = serviceKinds[s.serviceType] else { continue }
            let chars = s.characteristics.compactMap { c -> [String: Any]? in
                guard let k = charKeys[c.characteristicType] else { return nil }
                var o: [String: Any] = ["id": c.uniqueIdentifier.uuidString, "key": k, "value": jsonValue(c.value),
                                        "writable": c.properties.contains(HMCharacteristicPropertyWritable)]
                if let md = c.metadata {
                    if let f = md.format { o["format"] = f }
                    if let v = md.minimumValue { o["min"] = v }
                    if let v = md.maximumValue { o["max"] = v }
                    if let v = md.stepValue { o["step"] = v }
                    if let u = md.units { o["units"] = u }
                }
                return o
            }
            if chars.isEmpty { continue }
            services.append(["id": s.uniqueIdentifier.uuidString, "name": s.name, "kind": kind, "primary": s.isPrimaryService,
                             "secure": secureKinds.contains(kind), "characteristics": chars])
        }
        return ["id": a.uniqueIdentifier.uuidString, "name": a.name, "room": (a.room?.uniqueIdentifier ?? def).uuidString,
                "reachable": a.isReachable, "category": a.category.localizedDescription, "services": services]
    }

    func scenes(home id: String?) throws -> [String: Any] {
        let h = try home(id)
        return ["home": h.uniqueIdentifier.uuidString, "scenes": h.actionSets.map { s -> [String: Any] in
            ["id": s.uniqueIdentifier.uuidString, "name": s.name, "type": s.actionSetType, "secure": isSecure(s),
             "actions": s.actions.count]
        }]
    }

    /// a scene that locks, unlocks or opens something
    private func isSecure(_ s: HMActionSet) -> Bool {
        s.actions.contains { act in
            guard let w = act as? HMCharacteristicWriteAction<NSCopying>, let svc = w.characteristic.service else { return false }
            return secureKinds.contains(serviceKinds[svc.serviceType] ?? "")
        }
    }

    func runScene(_ body: [String: Any], done: @escaping (Result<[String: Any], APIError>) -> Void) {
        guard let id = body["id"] as? String else { done(.failure(APIError(status: 400, message: "id missing"))); return }
        guard loaded, let m = manager else { done(.failure(APIError(status: 503, message: "Apple Home hasn't loaded yet"))); return }
        for h in m.homes {
            guard let s = h.actionSets.first(where: { $0.uniqueIdentifier.uuidString == id }) else { continue }
            if isSecure(s) && body["confirmed"] as? Bool != true {
                done(.failure(APIError(status: 403, message: "this scene locks, unlocks or opens something: it needs \"confirmed\": true"))); return
            }
            h.executeActionSet(s) { err in
                if let err { done(.failure(APIError(status: 502, message: err.localizedDescription))) }
                else { done(.success(["id": id])) }
            }
            return
        }
        done(.failure(APIError(status: 404, message: "no such scene")))
    }

    func readCharacteristic(_ id: String, done: @escaping (Result<[String: Any], APIError>) -> Void) {
        do {
            let (_, a, _, c) = try find(characteristic: id)
            guard c.properties.contains(HMCharacteristicPropertyReadable) else { throw APIError(status: 400, message: "not readable") }
            c.readValue { err in
                if let err { done(.failure(APIError(status: 502, message: err.localizedDescription))); return }
                done(.success(["id": id, "key": charKeys[c.characteristicType] ?? "", "value": jsonValue(c.value), "reachable": a.isReachable]))
            }
        } catch let e as APIError { done(.failure(e)) } catch {}
    }

    func writeCharacteristic(_ body: [String: Any], done: @escaping (Result<[String: Any], APIError>) -> Void) {
        do {
            guard let id = body["id"] as? String, let raw = body["value"] else { throw APIError(status: 400, message: "id and value") }
            let (_, a, s, c) = try find(characteristic: id)
            guard let k = charKeys[c.characteristicType], let kind = serviceKinds[s.serviceType] else { throw APIError(status: 403, message: "not exposed") }
            guard c.properties.contains(HMCharacteristicPropertyWritable) else { throw APIError(status: 400, message: "\(k) isn't writable") }
            if secureKinds.contains(kind) && body["confirmed"] as? Bool != true {
                throw APIError(status: 403, message: "a \(kind) write needs \"confirmed\": true")
            }
            guard a.isReachable else { throw APIError(status: 409, message: "\(a.name) isn't reachable") }
            let v = try coerce(raw, c)
            c.writeValue(v) { [weak self] err in
                if let err { done(.failure(APIError(status: 502, message: err.localizedDescription))); return }
                let out = jsonValue(c.value ?? v)
                // HomeKit doesn't notify a write's own writer: tell the streams ourselves
                self?.onEvent?(["t": "value", "a": a.uniqueIdentifier.uuidString, "s": s.uniqueIdentifier.uuidString,
                                "c": id, "k": k, "v": out])
                done(.success(["id": id, "key": k, "value": out]))
            }
        } catch let e as APIError { done(.failure(e)) } catch {}
    }

    /// a JSON value as the characteristic's format wants it, inside its range
    private func coerce(_ raw: Any, _ c: HMCharacteristic) throws -> Any {
        let f = c.metadata?.format ?? ""
        let num: Double
        if let b = raw as? Bool { num = b ? 1 : 0 }
        else if let n = raw as? NSNumber { num = n.doubleValue }
        else { throw APIError(status: 400, message: "value must be a number or a boolean") }
        guard num.isFinite else { throw APIError(status: 400, message: "value must be finite") }
        if f == HMCharacteristicMetadataFormatBool { return num != 0 }
        var v = num
        if let lo = c.metadata?.minimumValue?.doubleValue, v < lo { v = lo }
        if let hi = c.metadata?.maximumValue?.doubleValue, v > hi { v = hi }
        if let st = c.metadata?.stepValue?.doubleValue, st > 0 {
            let base = c.metadata?.minimumValue?.doubleValue ?? 0
            v = base + (((v - base) / st).rounded() * st)
        }
        if f == HMCharacteristicMetadataFormatFloat { return NSNumber(value: v) }
        return NSNumber(value: Int(v.rounded()))
    }
}

/// a characteristic's value as JSON can carry it (Data and others as null)
func jsonValue(_ v: Any?) -> Any {
    switch v {
    case let n as NSNumber:
        if CFGetTypeID(n) == CFBooleanGetTypeID() { return n.boolValue }
        return n
    case let s as String: return s
    default: return NSNull()
    }
}
