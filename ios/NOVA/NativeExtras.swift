import UIKit
import UserNotifications
#if canImport(ActivityKit)
import ActivityKit
#endif

/// Dynamic Island, Mitteilungen und Teilen – wird aus BLEBridge benutzt.
final class NativeExtras {
    static let shared = NativeExtras()

    // Einstellungen aus der Web-App
    var island = false
    var notify = false
    var chargeV = 0.0
    var names: [String] = []
    var rider = ""
    var en = false      // App-Sprache Englisch?
    private func L(_ de: String, _ en: String) -> String { self.en ? en : de }

    private var lastAlarm = false, lastCrash = false, chargeSent = false
    private var lastContent = ""
    private var connectedName = "JoyorS5-Licht"

    func apply(cfg a: [String: Any]) {
        island = a["island"] as? Bool ?? false
        notify = a["notify"] as? Bool ?? false
        chargeV = a["chargeV"] as? Double ?? 0
        names = a["names"] as? [String] ?? names
        rider = a["name"] as? String ?? ""
        en = (a["lang"] as? String) == "en"
        if !island { endActivity() }
    }

    // MARK: Zustand vom Roller (JSON aus der Status-Characteristic)
    func state(_ data: Data, device: String?) {
        guard let j = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else { return }
        if let d = device { connectedName = d }
        let mode = j["mode"] as? Int ?? 0
        let v = (j["v"] as? NSNumber)?.doubleValue ?? 0
        let alarm = j["alarm"] as? Bool ?? false
        let crash = j["crash"] as? Bool ?? false
        let pct = v > 1 ? Int((max(0, min(1, (v - 39) / (54.6 - 39))) * 100).rounded()) : 0

        if notify {
            if alarm && !lastAlarm { post("Alarm!", L("Dein Roller wurde bewegt.", "Your scooter was moved.")) }
            if crash && !lastCrash { post(L("Sturz erkannt", "Crash detected"), L("Der Warnblinker ist an. Alles okay?", "Hazard lights are on. Everything okay?")) }
            if chargeV > 0, v >= chargeV, !chargeSent { chargeSent = true; post(L("Akku geladen", "Battery charged"), L("Akku bei \(pct) % – du kannst abstecken.", "Battery at \(pct) % – you can unplug.")) }
        }
        if v < chargeV - 0.6 { chargeSent = false }
        lastAlarm = alarm; lastCrash = crash

        if island {
            let name = mode >= 0 && mode < names.count ? names[mode] : L("Modus \(mode)", "Mode \(mode)")
            updateActivity(mode: name, modeId: mode, battery: pct, volt: v, alarm: alarm)
        }
    }
    func disconnected() { endActivity() }

    // MARK: Test der Dynamic Island (ohne Roller)
    private var testTimer: Timer?
    private var testTask: UIBackgroundTaskIdentifier = .invalid
    /// Gibt eine Fehlermeldung zurück oder nil, wenn der Test läuft.
    func runIslandTest() -> String? {
        #if canImport(ActivityKit)
        guard #available(iOS 16.1, *) else { return L("Live-Aktivitäten gibt es erst ab iOS 16.1.", "Live Activities need iOS 16.1 or newer.") }
        guard ActivityAuthorizationInfo().areActivitiesEnabled else {
            return L("Live-Aktivitäten sind für NOVA aus: iPhone-Einstellungen → NOVA → Live-Aktivitäten einschalten.", "Live Activities are off for NOVA: iPhone Settings → NOVA → turn on Live Activities.")
        }
        testTimer?.invalidate(); endActivity()
        let steps: [(Int, String, Int, Double, Bool)] = [
            (1, L("Blinker links", "Left turn signal"), 84, 52.1, false), (2, L("Blinker rechts", "Right turn signal"), 83, 52.0, false), (3, L("Warnblinker", "Hazard"), 82, 51.9, false),
            (8, L("Alle an", "All on"), 80, 51.7, false), (21, "Knight Rider", 79, 51.6, false), (0, L("Aus", "Off"), 79, 51.6, true), (9, L("Vorne an", "Front on"), 78, 51.5, false)]
        var i = 0
        testTask = UIApplication.shared.beginBackgroundTask(withName: "NOVA-Test") { [weak self] in self?.stopTest() }
        let tick = { [weak self] in
            guard let self else { return }
            if i >= steps.count + 2 { self.stopTest(); return }
            let s = steps[min(i, steps.count - 1)]
            self.lastContent = ""
            self.updateActivity(mode: s.1, modeId: s.0, battery: s.2, volt: s.3, alarm: s.4)
            i += 1
        }
        tick()
        testTimer = Timer.scheduledTimer(withTimeInterval: 4, repeats: true) { _ in tick() }
        return nil
        #else
        return L("Live-Aktivitäten werden hier nicht unterstützt.", "Live Activities aren’t supported here.")
        #endif
    }
    private func stopTest() {
        testTimer?.invalidate(); testTimer = nil
        DispatchQueue.main.asyncAfter(deadline: .now() + 3) { [weak self] in self?.endActivity() }
        if testTask != .invalid { UIApplication.shared.endBackgroundTask(testTask); testTask = .invalid }
    }

    // MARK: Mitteilungen
    func requestPermission(_ done: @escaping (Bool) -> Void) {
        UNUserNotificationCenter.current().requestAuthorization(options: [.alert, .sound]) { ok, _ in DispatchQueue.main.async { done(ok) } }
    }
    func post(_ title: String, _ body: String) {
        let c = UNMutableNotificationContent()
        c.title = title; c.body = body; c.sound = .default
        UNUserNotificationCenter.current().add(UNNotificationRequest(identifier: UUID().uuidString, content: c, trigger: nil))
    }

    // MARK: Dynamic Island
    private var activityRef: Any?
    private func updateActivity(mode: String, modeId: Int, battery: Int, volt: Double, alarm: Bool) {
        #if canImport(ActivityKit)
        guard #available(iOS 16.1, *) else { return }
        guard ActivityAuthorizationInfo().areActivitiesEnabled else { return }
        let key = "\(modeId)|\(battery)|\(Int(volt * 10))|\(alarm)"
        if key == lastContent, activityRef != nil { return }
        lastContent = key
        let st = NovaAttributes.ContentState(mode: mode, modeId: modeId, battery: battery, volt: volt, alarm: alarm)
        if let a = activityRef as? Activity<NovaAttributes> {
            Task { await a.update(using: st) }
        } else {
            let attr = NovaAttributes(name: rider.isEmpty ? connectedName : rider, start: Date())
            activityRef = try? Activity.request(attributes: attr, contentState: st, pushType: nil)
        }
        #endif
    }
    func endActivity() {
        #if canImport(ActivityKit)
        guard #available(iOS 16.1, *) else { return }
        lastContent = ""
        if let a = activityRef as? Activity<NovaAttributes> { Task { await a.end(dismissalPolicy: .immediate) } }
        activityRef = nil
        for a in Activity<NovaAttributes>.activities { Task { await a.end(dismissalPolicy: .immediate) } }
        #endif
    }

    // MARK: Teilen (Export-Dateien)
    func share(name: String, data: Data, from vc: UIViewController?) -> Bool {
        let safe = name.replacingOccurrences(of: "/", with: "_")
        let url = FileManager.default.temporaryDirectory.appendingPathComponent(safe)
        do { try data.write(to: url, options: .atomic) } catch { return false }
        guard let vc else { return false }
        let av = UIActivityViewController(activityItems: [url], applicationActivities: nil)
        if let pop = av.popoverPresentationController { pop.sourceView = vc.view; pop.sourceRect = CGRect(x: vc.view.bounds.midX, y: vc.view.bounds.maxY - 80, width: 1, height: 1) }
        vc.present(av, animated: true)
        return true
    }
}
