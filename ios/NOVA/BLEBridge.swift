import UIKit
import WebKit
import CoreBluetooth

/// Übersetzt die Web-Bluetooth-Aufrufe aus bridge.js in CoreBluetooth.
final class BLEBridge: NSObject, WKScriptMessageHandler, CBCentralManagerDelegate, CBPeripheralDelegate {
    private weak var web: WKWebView?
    private weak var presenter: UIViewController?
    private var cm: CBCentralManager!

    private var peripherals: [String: CBPeripheral] = [:]
    private var whenReady: [(Int, () -> Void)] = []

    // offene Anfragen (Callback-IDs)
    private var pConnect: [String: [Int]] = [:]
    private var pService: [String: [Int]] = [:]          // pid|s
    private var pChar: [String: [Int]] = [:]             // pid|s|c
    private var pRead: [String: [Int]] = [:]
    private var pWrite: [String: [Int]] = [:]
    private var pNotify: [String: [Int]] = [:]
    private var pRSSI: [String: [Int]] = [:]
    private var internalRead: Set<String> = []
    private static let stateUUID = "7a1e0003-4b2a-4c3d-9e5f-1a2b3c4d5e6f"

    // Geräteauswahl
    private var picker: DevicePicker?
    private var pickId = 0
    private var pickFilter: (services: [CBUUID], prefix: [String], all: Bool) = ([], [], true)

    private static let lastKey = "nova.lastDevice"

    init(webView: WKWebView, presenter: UIViewController) {
        self.web = webView
        self.presenter = presenter
        super.init()
        cm = CBCentralManager(delegate: self, queue: .main, options: [CBCentralManagerOptionShowPowerAlertKey: true])
    }

    // MARK: - JS <-> Native
    func userContentController(_ ucc: WKUserContentController, didReceive message: WKScriptMessage) {
        // Nur die NOVA-Seite im Hauptfenster darf Bluetooth steuern – keine fremden Seiten oder iframes.
        guard message.frameInfo.isMainFrame,
              WebViewController.isTrusted(message.frameInfo.securityOrigin),
              WebViewController.isTrusted(message.webView?.url) else { return }
        guard let body = message.body as? [String: Any], let id = body["id"] as? Int, let cmd = body["cmd"] as? String else { return }
        let a = body["args"] as? [String: Any] ?? [:]
        switch cmd {
        case "cfg":
            NativeExtras.shared.apply(cfg: a); ok(id, true); return
        case "notifyPerm":
            NativeExtras.shared.requestPermission { [weak self] granted in self?.ok(id, granted) }; return
        case "activityTest":
            if let err = NativeExtras.shared.runIslandTest() { return fail(id, "NotSupportedError", err) }
            ok(id, true); return
        case "notify":
            NativeExtras.shared.post(a["title"] as? String ?? "NOVA", a["body"] as? String ?? ""); ok(id, true); return
        case "share":
            guard let b = a["b64"] as? String, let d = Data(base64Encoded: b) else { return fail(id, "DataError", "Keine Daten.") }
            let shown = NativeExtras.shared.share(name: a["name"] as? String ?? "NOVA.txt", data: d, from: presenter)
            return shown ? ok(id, true) : fail(id, "AbortError", "Teilen nicht möglich.")
        default: break
        }
        ready(id) { [weak self] in self?.handle(id, cmd, a) }
    }

    private func ready(_ id: Int, _ f: @escaping () -> Void) {
        switch cm.state {
        case .poweredOn: f()
        case .unknown, .resetting: whenReady.append((id, f))
        case .unauthorized: fail(id, "NotAllowedError", "NOVA darf kein Bluetooth benutzen – Einstellungen → NOVA → Bluetooth erlauben.")
        case .poweredOff: fail(id, "NotFoundError", "Bluetooth ist aus.")
        default: fail(id, "NotSupportedError", "Bluetooth wird nicht unterstützt.")
        }
    }

    private func handle(_ id: Int, _ cmd: String, _ a: [String: Any]) {
        let pid = a["id"] as? String ?? ""
        switch cmd {
        case "request": request(id, a)
        case "devices":
            var list: [[String: Any]] = []
            if let s = UserDefaults.standard.string(forKey: Self.lastKey), let u = UUID(uuidString: s),
               let p = cm.retrievePeripherals(withIdentifiers: [u]).first {
                peripherals[p.identifier.uuidString] = p
                list.append(["id": p.identifier.uuidString, "name": p.name ?? "NOVA"])
            }
            ok(id, list)
        case "connect":
            guard let p = peripherals[pid] else { return fail(id, "NotFoundError", "Gerät unbekannt.") }
            if p.state == .connected { return ok(id, true) }
            pConnect[pid, default: []].append(id)
            p.delegate = self
            cm.connect(p, options: nil)
        case "rssi":
            guard let p = peripherals[pid], p.state == .connected else { return fail(id, "NetworkError", "Nicht verbunden.") }
            pRSSI[pid, default: []].append(id)
            p.delegate = self
            p.readRSSI()
        case "disconnect":
            if let p = peripherals[pid] { cm.cancelPeripheralConnection(p) }
            ok(id, true)
        case "service":
            guard let p = peripherals[pid], p.state == .connected else { return fail(id, "NetworkError", "Nicht verbunden.") }
            let s = a["s"] as? String ?? ""
            if findService(p, s) != nil { return ok(id, true) }
            pService[pid + "|" + s, default: []].append(id)
            p.discoverServices([CBUUID(string: s)])
        case "char":
            let s = a["s"] as? String ?? "", c = a["c"] as? String ?? ""
            guard let p = peripherals[pid], let sv = findService(p, s) else { return fail(id, "NotFoundError", "Dienst nicht gefunden.") }
            if let ch = findChar(sv, c) { return ok(id, props(ch)) }
            pChar[pid + "|" + s + "|" + c, default: []].append(id)
            p.discoverCharacteristics([CBUUID(string: c)], for: sv)
        case "read":
            guard let r = lookup(a) else { return fail(id, "NotFoundError", "Eigenschaft nicht gefunden.") }
            let (p, ch, k) = r
            pRead[k, default: []].append(id)
            p.readValue(for: ch)
        case "write":
            guard let r = lookup(a) else { return fail(id, "NotFoundError", "Eigenschaft nicht gefunden.") }
            let (p, ch, k) = r
            let data = Data(base64Encoded: a["v"] as? String ?? "") ?? Data()
            if a["r"] as? Bool ?? true {
                pWrite[k, default: []].append(id)
                p.writeValue(data, for: ch, type: .withResponse)
            } else {
                p.writeValue(data, for: ch, type: .withoutResponse)
                ok(id, true)
            }
        case "notify":
            guard let r = lookup(a) else { return fail(id, "NotFoundError", "Eigenschaft nicht gefunden.") }
            let (p, ch, k) = r
            let on = a["on"] as? Bool ?? true
            if ch.isNotifying == on { return ok(id, true) }
            pNotify[k, default: []].append(id)
            p.setNotifyValue(on, for: ch)
        default:
            fail(id, "NotSupportedError", "Unbekannter Befehl \(cmd)")
        }
    }

    // MARK: - Geräteauswahl
    private func request(_ id: Int, _ a: [String: Any]) {
        if picker != nil { return fail(id, "InvalidStateError", "Auswahl läuft schon.") }
        let svcs = (a["services"] as? [String] ?? []).map { CBUUID(string: $0) }
        pickFilter = (svcs, a["prefix"] as? [String] ?? [], a["all"] as? Bool ?? svcs.isEmpty)
        pickId = id
        let pk = DevicePicker()
        pk.onPick = { [weak self] p in
            guard let self else { return }
            self.cm.stopScan(); self.picker = nil
            self.peripherals[p.identifier.uuidString] = p
            self.ok(self.pickId, ["id": p.identifier.uuidString, "name": pk.name(for: p)])
        }
        pk.onCancel = { [weak self] in
            guard let self else { return }
            self.cm.stopScan(); self.picker = nil
            self.fail(self.pickId, "NotFoundError", "Kein Gerät ausgewählt.")
        }
        picker = pk
        let nav = UINavigationController(rootViewController: pk)
        nav.overrideUserInterfaceStyle = .dark
        if let sheet = nav.sheetPresentationController { sheet.detents = [.medium(), .large()]; sheet.prefersGrabberVisible = true }
        presenter?.present(nav, animated: true)
        // bereits verbundene NOVA-Geräte gleich anzeigen
        if !pickFilter.services.isEmpty {
            for p in cm.retrieveConnectedPeripherals(withServices: pickFilter.services) { pk.add(p, name: p.name, rssi: 0) }
        }
        cm.scanForPeripherals(withServices: pickFilter.all ? nil : pickFilter.services,
                              options: [CBCentralManagerScanOptionAllowDuplicatesKey: false])
    }

    func centralManager(_ central: CBCentralManager, didDiscover p: CBPeripheral,
                        advertisementData ad: [String: Any], rssi: NSNumber) {
        guard let pk = picker else { return }
        let name = (ad[CBAdvertisementDataLocalNameKey] as? String) ?? p.name
        if !pickFilter.all, !pickFilter.prefix.isEmpty {
            guard let n = name, pickFilter.prefix.contains(where: { n.hasPrefix($0) }) else { return }
        }
        if pickFilter.all && name == nil { return }      // namenlose Geräte ausblenden
        pk.add(p, name: name, rssi: rssi.intValue)
    }

    // MARK: - CoreBluetooth
    func centralManagerDidUpdateState(_ central: CBCentralManager) {
        guard central.state != .unknown && central.state != .resetting else { return }
        let q = whenReady; whenReady = []
        q.forEach { ready($0.0, $0.1) }   // jetzt an oder mit Fehlermeldung
        if central.state != .poweredOn, picker != nil { picker?.dismiss(animated: true) }
    }

    func centralManager(_ central: CBCentralManager, didConnect p: CBPeripheral) {
        let pid = p.identifier.uuidString
        UserDefaults.standard.set(pid, forKey: Self.lastKey)
        (pConnect.removeValue(forKey: pid) ?? []).forEach { ok($0, true) }
    }

    func centralManager(_ central: CBCentralManager, didFailToConnect p: CBPeripheral, error: Error?) {
        let pid = p.identifier.uuidString
        (pConnect.removeValue(forKey: pid) ?? []).forEach { fail($0, "NetworkError", error.map(Self.explain) ?? "Verbindung fehlgeschlagen.") }
    }

    func centralManager(_ central: CBCentralManager, didDisconnectPeripheral p: CBPeripheral, error: Error?) {
        let pid = p.identifier.uuidString
        let msg = "Verbindung getrennt."
        (pConnect.removeValue(forKey: pid) ?? []).forEach { fail($0, "NetworkError", msg) }
        for dict in [\BLEBridge.pService, \BLEBridge.pChar, \BLEBridge.pRead, \BLEBridge.pWrite, \BLEBridge.pNotify] {
            for (k, ids) in self[keyPath: dict] where k.hasPrefix(pid) { ids.forEach { fail($0, "NetworkError", msg) }; self[keyPath: dict][k] = nil }
        }
        for i in pRSSI.removeValue(forKey: pid) ?? [] { fail(i, "NetworkError", msg) }
        NativeExtras.shared.disconnected()
        event("disc", ["id": pid])
    }

    func peripheral(_ p: CBPeripheral, didReadRSSI RSSI: NSNumber, error: Error?) {
        let ids = pRSSI.removeValue(forKey: p.identifier.uuidString) ?? []
        if let e = error { ids.forEach { fail($0, "NetworkError", e.localizedDescription) } } else { ids.forEach { ok($0, RSSI.intValue) } }
    }

    func peripheral(_ p: CBPeripheral, didDiscoverServices error: Error?) {
        let pid = p.identifier.uuidString
        for (k, ids) in pService where k.hasPrefix(pid + "|") {
            let s = String(k.dropFirst(pid.count + 1))
            if findService(p, s) != nil { ids.forEach { ok($0, true) } }
            else { ids.forEach { fail($0, "NotFoundError", "Dienst nicht gefunden – ist das ein NOVA-Gerät?") } }
            pService[k] = nil
        }
    }

    func peripheral(_ p: CBPeripheral, didDiscoverCharacteristicsFor sv: CBService, error: Error?) {
        let pre = p.identifier.uuidString + "|" + Self.norm(sv.uuid) + "|"
        for (k, ids) in pChar where k.hasPrefix(pre) {
            let c = String(k.dropFirst(pre.count))
            if let ch = findChar(sv, c) { ids.forEach { ok($0, props(ch)) } }
            else { ids.forEach { fail($0, "NotFoundError", "Eigenschaft nicht gefunden.") } }
            pChar[k] = nil
        }
    }

    func peripheral(_ p: CBPeripheral, didUpdateValueFor ch: CBCharacteristic, error: Error?) {
        let k = key(p, ch)
        let isState = Self.norm(ch.uuid) == Self.stateUUID
        // eigene Leseanfrage im Hintergrund (Dynamic Island, Mitteilungen)
        if internalRead.remove(k) != nil {
            if error == nil, let v = ch.value { NativeExtras.shared.state(v, device: p.name) }
            if pRead[k]?.isEmpty ?? true { return }      // niemand aus der Web-App wartet
        } else if isState, error == nil, let v = ch.value, pRead[k]?.isEmpty == false {
            NativeExtras.shared.state(v, device: p.name)
        }
        // Benachrichtigung im Hintergrund: den ganzen Status selbst lesen, weil die Web-App dann schläft
        if isState, ch.isNotifying, error == nil, pRead[k] == nil,
           UIApplication.shared.applicationState != .active,
           NativeExtras.shared.island || NativeExtras.shared.notify {
            internalRead.insert(k)
            p.readValue(for: ch)
        }
        let b64 = (ch.value ?? Data()).base64EncodedString()
        if let ids = pRead.removeValue(forKey: k), !ids.isEmpty {
            if let e = error { ids.forEach { fail($0, "SecurityError", Self.explain(e)) } }
            else { ids.forEach { ok($0, b64) } }
            return
        }
        if ch.isNotifying, error == nil {
            event("val", ["id": p.identifier.uuidString, "s": Self.norm(ch.service?.uuid), "c": Self.norm(ch.uuid), "v": b64])
        }
    }

    func peripheral(_ p: CBPeripheral, didWriteValueFor ch: CBCharacteristic, error: Error?) {
        let k = key(p, ch)
        guard var ids = pWrite[k], !ids.isEmpty else { return }
        let first = ids.removeFirst(); pWrite[k] = ids.isEmpty ? nil : ids
        if let e = error { fail(first, "SecurityError", Self.explain(e)) } else { ok(first, true) }
    }

    func peripheral(_ p: CBPeripheral, didUpdateNotificationStateFor ch: CBCharacteristic, error: Error?) {
        let ids = pNotify.removeValue(forKey: key(p, ch)) ?? []
        if let e = error { ids.forEach { fail($0, "SecurityError", Self.explain(e)) } } else { ids.forEach { ok($0, true) } }
    }

    // MARK: - Helfer
    static func norm(_ u: CBUUID?) -> String {
        guard let u else { return "" }
        let s = u.uuidString.lowercased()
        if s.count == 4 { return "0000\(s)-0000-1000-8000-00805f9b34fb" }
        if s.count == 8 { return "\(s)-0000-1000-8000-00805f9b34fb" }
        return s
    }
    private func findService(_ p: CBPeripheral, _ s: String) -> CBService? { p.services?.first { Self.norm($0.uuid) == s } }
    private func findChar(_ sv: CBService, _ c: String) -> CBCharacteristic? { sv.characteristics?.first { Self.norm($0.uuid) == c } }
    private func key(_ p: CBPeripheral, _ ch: CBCharacteristic) -> String {
        p.identifier.uuidString + "|" + Self.norm(ch.service?.uuid) + "|" + Self.norm(ch.uuid)
    }
    private func lookup(_ a: [String: Any]) -> (CBPeripheral, CBCharacteristic, String)? {
        let pid = a["id"] as? String ?? "", s = a["s"] as? String ?? "", c = a["c"] as? String ?? ""
        guard let p = peripherals[pid], let sv = findService(p, s), let ch = findChar(sv, c) else { return nil }
        return (p, ch, pid + "|" + s + "|" + c)
    }
    private func props(_ ch: CBCharacteristic) -> [String: Bool] {
        let pr = ch.properties
        return ["read": pr.contains(.read), "write": pr.contains(.write),
                "writeWithoutResponse": pr.contains(.writeWithoutResponse),
                "notify": pr.contains(.notify), "indicate": pr.contains(.indicate)]
    }

    private func js(_ s: String) { DispatchQueue.main.async { self.web?.evaluateJavaScript(s, completionHandler: nil) } }
    private func json(_ v: Any) -> String {
        if let d = try? JSONSerialization.data(withJSONObject: v, options: [.fragmentsAllowed]), let s = String(data: d, encoding: .utf8) { return s }
        return "null"
    }
    private func ok(_ id: Int, _ v: Any) { js("window.__novaResolve(\(id),true,\(json(v)))") }
    /// iOS-Fehler zur Kopplung verständlich machen
    static func explain(_ e: Error) -> String {
        let ns = e as NSError
        if ns.domain == CBATTErrorDomain, [5, 8, 15].contains(ns.code) {
            return "Kopplung nötig – gib die PIN aus der Firmware ein."
        }
        if ns.domain == CBErrorDomain, ns.code == 14 {   // peerRemovedPairingInformation
            return "Die Kopplung passt nicht mehr. iPhone-Einstellungen → Bluetooth → JoyorS5-Licht → „Dieses Gerät ignorieren“, dann neu verbinden."
        }
        return e.localizedDescription
    }
    private func fail(_ id: Int, _ name: String, _ msg: String) { js("window.__novaResolve(\(id),false,\(json(["name": name, "message": msg])))") }
    private func event(_ t: String, _ d: [String: Any]) { js("window.__novaEvent(\(json(t)),\(json(d)))") }
}
